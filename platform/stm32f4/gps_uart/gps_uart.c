// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GPS NMEA on a receive-only STM32F4 USART (gps_uart.h; docs/spec/hardware-md380.md 13, hardware-md9600.md 13)
#include <stddef.h>
#include "gps_uart/gps_uart.h"
#include "config.h"
#include "hal_time.h"
#include "gps/gps_rx/gps_rx.h"
#include "gps/gps_rx/gps_baud.h"
#include "gps/gps_rx/gps_power.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"
#if CONFIG_GPS
#include "position/position.h"
#endif

#define GPS_TASK_STACK		384	// words: the position service's NMEA parser runs on it
#if __has_include("stack_sizes.h")
#include "stack_sizes.h"	// this build's own task stacks with STACK_SIZES=1 (docs/dev/stack-check.md)
#endif
#ifdef STACK_WORDS_GPS
#undef GPS_TASK_STACK
#define GPS_TASK_STACK	STACK_WORDS_GPS
#endif
#define GPS_TASK_PRIORITY	1
#define GPS_POLL_MS		20
#define GPS_IRQ_PRIORITY	7	// numerically >= 4: may call FreeRTOS, doesn't need to
#define NO_TIMEOUT		0xFFFFFFFFu	// gps_rx never gives up on its own: the rate hunt decides

static const stm32_gps_cfg_t *cfg;
static gps_rx_t rx;
static gps_baud_t hunt;
static volatile bool present;
static gps_power_t power;		// the probe, then the setting (gps_enable)
static volatile uint32_t baud;
static TaskHandle_t task;		// set once: a task that deleted itself keeps its stack (app/rtos_static.h)

void stm32_gps_irq(void)
{
	USART_TypeDef *u = cfg->uart;
	uint32_t sr = u->SR;
	uint8_t c = (uint8_t)u->DR;	// reading SR then DR clears RXNE and the error flags
	if (sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
		gps_rx_error(&rx);
		return;
	}
	if (sr & USART_SR_RXNE) {
		gps_rx_byte(&rx, c);
	}
}

static bool on_apb2(const USART_TypeDef *u)
{
	return u == USART1 || u == USART6;
}

static void clock_on(bool on)
{
	USART_TypeDef *u = cfg->uart;
	uint32_t bit = u == USART1 ? RCC_APB2ENR_USART1EN : u == USART6 ? RCC_APB2ENR_USART6EN :
		       u == USART2 ? RCC_APB1ENR_USART2EN : u == USART3 ? RCC_APB1ENR_USART3EN :
		       u == UART4 ? RCC_APB1ENR_UART4EN : RCC_APB1ENR_UART5EN;
	volatile uint32_t *en = on_apb2(u) ? &RCC->APB2ENR : &RCC->APB1ENR;
	if (on) {
		*en |= bit;
	} else {
		*en &= ~bit;
	}
	(void)*en;
}

static void uart_rate(uint32_t rate)
{
	USART_TypeDef *u = cfg->uart;
	uint32_t pclk = on_apb2(u) ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
	u->CR1 = 0;
	u->BRR = (pclk + rate / 2u) / rate;	// oversampling by 16
	u->CR2 = 0;
	u->CR3 = 0;
	(void)u->SR;
	(void)u->DR;
	u->CR1 = USART_CR1_UE | USART_CR1_RE | USART_CR1_RXNEIE;
	baud = rate;
}

static void uart_on(bool on)
{
	if (on) {
		clock_on(true);
		stm32_pin_af(cfg->rx_port, cfg->rx_pin, cfg->rx_af, false, GPIO_PULLUP);
		uart_rate(gps_baud_rate(&hunt));
		HAL_NVIC_SetPriority(cfg->irq, GPS_IRQ_PRIORITY, 0);
		HAL_NVIC_EnableIRQ(cfg->irq);
	} else {
		HAL_NVIC_DisableIRQ(cfg->irq);
		cfg->uart->CR1 = 0;
		clock_on(false);
		stm32_pin_in(cfg->rx_port, cfg->rx_pin, GPIO_NOPULL);
		baud = 0;
	}
}

// Characters and flagged characters received so far: any of them means something drives the line
static uint32_t activity(void)
{
	return rx.bytes + rx.uart_errors;
}

static void sentence(const char *s, uint8_t len, uint32_t now_ms)
{
#if CONFIG_GPS
	position_nmea(s, len, true, now_ms);
#else
	(void)s;
	(void)len;
	(void)now_ms;
#endif
}

static void gps_task(void *arg)
{
	(void)arg;
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(GPS_POLL_MS));
		if (power.on) {
			uint32_t now = hal_millis();
			gps_rx_state_t st = gps_rx_poll(&rx, now, sentence);
			switch (gps_baud_step(&hunt, st, now, activity())) {
			case GPS_BAUD_FOUND:
				if (!present) {
					present = true;
					gps_power_found(&power);
					if (cfg->found != NULL) {
						cfg->found();
					}
				}
				break;
			case GPS_BAUD_SWITCH:
				uart_rate(gps_baud_rate(&hunt));
				break;
			case GPS_BAUD_ABSENT:
				uart_on(false);		// no module: nothing more to do
				gps_power_absent(&power);
				if (cfg->absent != NULL) {
					cfg->absent();
				}
				vTaskDelete(NULL);
				break;
			default:
				break;
			}
		}
		// Settings > Location > GPS, once the module is known: the supply first on the way up, last on the way down,
		// so the USART never listens to an unpowered line. Back on, it takes the rate the hunt found
		if (gps_power_step(&power)) {
			if (power.on && cfg->power != NULL) {
				cfg->power(true);
			}
			uart_on(power.on);
			if (!power.on && cfg->power != NULL) {
				cfg->power(false);
			}
		}
	}
}

void stm32_gps_init(const stm32_gps_cfg_t *c)
{
	cfg = c;
	uint32_t now = hal_millis();
	gps_rx_init(&rx, now, NO_TIMEOUT);
	gps_baud_init(&hunt, c->rates, c->n_rates, c->listen_ms, now, 0);
	present = false;
	gps_power_init(&power);
	uart_on(true);
	if (task == NULL) {
		RTOS_TASK(gps_task, "gps", GPS_TASK_STACK, NULL, GPS_TASK_PRIORITY, &task);
	}
}

static bool gps_present(void)
{
	return present;
}

static void gps_enable(bool on)
{
	gps_power_set(&power, on);
}

static bool gps_running(void)
{
	return power.on;
}

static void gps_counts(uint32_t *good, uint32_t *bad, uint32_t *bytes)
{
	gps_rx_counts(&rx, good, bad, bytes);
}

static uint32_t gps_baud(void)
{
	return baud;
}

const hal_gps_t stm32_gps = {
	.present = gps_present,
	.enable = gps_enable,
	.running = gps_running,
	.counts = gps_counts,
	.baud = gps_baud,
};
