// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GPS NMEA on an STM32U5 USART (gps_uart.h)
#include <stddef.h>
#include "gps_uart/gps_uart.h"
#include "config.h"
#include "hal_time.h"
#include "gps/gps_rx/gps_rx.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"
#if CONFIG_GPS
#include "position/position.h"
#endif

#define GPS_TASK_STACK		272	// words: the APRS NMEA parser and the scan's usable check run on it (make stack-check:
				// 728 bytes deep, plus the port's 212 and the 128 margin)
#define GPS_TASK_PRIORITY	1
#define GPS_POLL_MS		20
#define GPS_IRQ_PRIORITY	7	// numerically >= 4: may call FreeRTOS, doesn't need to

static const u5_gps_cfg_t *cfg;
static gps_rx_t rx;
static volatile bool present;
static volatile bool want = true;	// the setting, as u5_gps_enable last had it; on until the UI says otherwise
static volatile bool running;		// the module is powered and the USART listening (the task's own state)
static bool set_up;			// the set-up went out since the module was last powered on (task only)
static TaskHandle_t task;		// set once: a task that deleted itself keeps its stack (app/rtos_static.h)

void u5_gps_irq(void)
{
	USART_TypeDef *u = cfg->uart;
	uint32_t st = u->ISR;
	uint8_t c = (uint8_t)u->RDR;	// clears RXNE; the error flags clear through ICR
	u->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF;
	// A framing or noise error spoils the byte. An overrun doesn't: RDR keeps the good one
	if (st & (USART_ISR_FE | USART_ISR_NE)) {
		gps_rx_error(&rx);
		return;
	}
	if (st & USART_ISR_RXNE_RXFNE) {
		gps_rx_byte(&rx, c);
	}
}

// USART1 is on APB2, the others on APB1
static void clock_on(bool on)
{
	USART_TypeDef *u = cfg->uart;
	bool apb2 = u == USART1;
	volatile uint32_t *en = apb2 ? &RCC->APB2ENR : &RCC->APB1ENR1;
	uint32_t bit = apb2 ? RCC_APB2ENR_USART1EN : u == USART2 ? RCC_APB1ENR1_USART2EN :
		       u == USART3 ? RCC_APB1ENR1_USART3EN : u == UART4 ? RCC_APB1ENR1_UART4EN : RCC_APB1ENR1_UART5EN;
	u5_clock_bit(en, bit, on);
}

// The RX and TX pins' alternate function: 7 for USART1..3, 8 for UART4 and UART5 (the data sheet's pin table)
static uint8_t uart_af(void)
{
	return (cfg->uart == UART4 || cfg->uart == UART5) ? 8u : 7u;
}

// Polled: the set-up is a few dozen characters, sent once per power-on from the task (gps_setup.h)
static void tx_byte(uint8_t c)
{
	USART_TypeDef *u = cfg->uart;
	while ((u->ISR & USART_ISR_TXE_TXFNF) == 0) {
	}
	u->TDR = c;
}

// The supply and the receive path together. The RX pin stays a floating input: the USART takes an input pin as is, and
// a pull-up would feed an unpowered module through its TX line
static void gps_on(bool on)
{
	USART_TypeDef *u = cfg->uart;
	if (on) {
		if (cfg->power != NULL) {
			cfg->power(true);
		}
		clock_on(true);
		u->CR1 = 0;
		u->PRESC = 0;
		u->BRR = (u5_pclk_hz() + cfg->baud / 2u) / cfg->baud;	// the plain clock / baud divider
		u->CR2 = 0;
		u->CR3 = 0;
		u->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF;
		(void)u->RDR;
		u->CR1 = USART_CR1_UE | USART_CR1_RE | USART_CR1_RXNEIE_RXFNEIE | (cfg->setup_n != 0 ? USART_CR1_TE : 0u);
		if (cfg->setup_n != 0) {
			u5_pin_af(cfg->tx_port, cfg->tx_pin, uart_af(), false);
		}
		NVIC_SetPriority(cfg->irq, GPS_IRQ_PRIORITY);
		NVIC_EnableIRQ(cfg->irq);
	} else {
		NVIC_DisableIRQ(cfg->irq);
		if (cfg->setup_n != 0) {
			// After the last character has left (TC): a set-up sent just before would otherwise be cut off
			while ((u->ISR & USART_ISR_TC) == 0) {
			}
			u5_pin_in(cfg->tx_port, cfg->tx_pin, U5_PULL_NONE);
		}
		set_up = false;		// the module forgets an unsaved set-up with its supply
		u->CR1 = 0;
		clock_on(false);
		if (cfg->power != NULL) {
			cfg->power(false);
		}
	}
}

static void sentence(const char *s, uint8_t len, uint32_t now_ms)
{
	if (!set_up) {
		const gps_setup_t *m = gps_setup_find(cfg->setup, cfg->setup_n, s, len);
		if (m != NULL) {
			set_up = true;
			gps_setup_send(m->send, tx_byte);
		}
	}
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
	// Powered here, not in u5_gps_init: the board's power switch may need the RTOS or a part the radio sets up
	// later. The listen time starts with it
	gps_rx_init(&rx, hal_millis(), cfg->listen_ms);
	gps_on(true);
	running = true;
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(GPS_POLL_MS));
		if (running) {
			switch (gps_rx_poll(&rx, hal_millis(), sentence)) {
			case GPS_RX_FOUND:
				present = true;
				break;
			case GPS_RX_ABSENT:
				gps_on(false);		// no module answered: don't keep its supply on
				running = false;
				vTaskDelete(NULL);
				break;
			default:
				break;
			}
		}
		// The setting decides once the module is known (a probe ends with the first sentence, whatever it says)
		if (present && want != running) {
			gps_on(want);
			running = want;
		}
	}
}

void u5_gps_init(const u5_gps_cfg_t *c)
{
	cfg = c;
	present = false;
	u5_pin_rx(c->rx_port, c->rx_pin, uart_af(), U5_PULL_NONE);
	if (task == NULL) {
		RTOS_TASK(gps_task, "gps", GPS_TASK_STACK, NULL, GPS_TASK_PRIORITY, &task);
	}
}

bool u5_gps_present(void)
{
	return present;
}

void u5_gps_enable(bool on)
{
	want = on;
}

bool u5_gps_running(void)
{
	return running;
}

void u5_gps_counts(uint32_t *good, uint32_t *bad, uint32_t *bytes)
{
	gps_rx_counts(&rx, good, bad, bytes);
}

const hal_gps_t u5_gps = {
	.present = u5_gps_present,
	.enable = u5_gps_enable,
	.running = u5_gps_running,
	.counts = u5_gps_counts,
};
