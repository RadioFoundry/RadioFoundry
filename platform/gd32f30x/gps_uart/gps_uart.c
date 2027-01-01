// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GPS NMEA on a GD32F30x USART (gps_uart.h)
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

#define GPS_TASK_STACK		304	// words: the APRS NMEA parser runs on it (make stack-check: 868 bytes deep)
#define GPS_TASK_PRIORITY	1
#define GPS_START_PRIORITY	(configMAX_PRIORITIES - 1)	// above the start-up task (gps_rx_starting)
#define GPS_POLL_MS		20
#define GPS_IRQ_PRIORITY	7	// numerically >= 4: may call FreeRTOS, doesn't need to

static const gd32_gps_cfg_t *cfg;
static gps_rx_t rx;
static volatile bool present;
static volatile bool want = true;	// the setting, as gd32_gps_enable last had it; on until the UI says otherwise
static volatile bool running;		// the module is powered and the USART listening (the task's own state)
static bool set_up;			// the set-up went out since the module was last powered on (task only)
#if CONFIG_GPS && CONFIG_BENCH_DIAG
static volatile uint8_t systems;	// Settings > Location > Satellites (GPS_SYSTEMS_*)
#endif
static gps_systems_t sys;		// what the module has of it (task only); its line is ours with a set-up too
static TaskHandle_t starter;		// the start-up task, which calls gd32_gps_init
static TaskHandle_t task;		// set once: a task that deleted itself keeps its stack (app/rtos_static.h)

void gd32_gps_irq(void)
{
	gd32_usart_t *u = cfg->uart;
	uint32_t st = u->STAT0;
	uint8_t c = (uint8_t)u->DATA;	// reading STAT0 then DATA clears RBNE and the error flags
	if (st & (USART_STAT0_ORERR | USART_STAT0_FERR | USART_STAT0_NERR)) {
		gps_rx_error(&rx);
		return;
	}
	if (st & USART_STAT0_RBNE) {
		gps_rx_byte(&rx, c);
	}
}

// USART0 is on APB2, the others on APB1
static void clock_on(bool on)
{
	gd32_usart_t *u = cfg->uart;
	volatile uint32_t *en = u == USART0 ? &RCU_APB2EN : &RCU_APB1EN;
	uint32_t bit = u == USART0 ? RCU_APB2EN_USART0EN : u == USART1 ? RCU_APB1EN_USART1EN :
		       u == USART2 ? RCU_APB1EN_USART2EN : u == UART3 ? RCU_APB1EN_UART3EN : RCU_APB1EN_UART4EN;
	// Other tasks switch clocks in the same register: one that came between the read and the write would lose its bit
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	if (on) {
		*en |= bit;
	} else {
		*en &= ~bit;
	}
	(void)*en;
	__set_PRIMASK(primask);
}

// The set-up is a few dozen characters, sent once per power-on from the task (gps_setup.h). The task sleeps
// between them: a character takes 1 ms at 9600 baud, and during the start the task is above the audio's and level with
// the modem's
static void tx_byte(uint8_t c)
{
	gd32_usart_t *u = cfg->uart;
	while ((u->STAT0 & USART_STAT0_TBE) == 0) {
		vTaskDelay(1);
	}
	u->DATA = c;
}

static void tx_on(void)
{
	cfg->uart->CTL0 |= USART_CTL0_TEN;
	gd32_pin_af(cfg->tx_port, cfg->tx_pin, false);
}

// The supply and the receive path together. The RX pin stays a floating input: the USART takes an input pin as is, and
// a pull-up would feed an unpowered module through its TX line
static void gps_on(bool on)
{
	gd32_usart_t *u = cfg->uart;
	if (on) {
		if (cfg->power != NULL) {
			cfg->power(true);
		}
		clock_on(true);
		uint32_t pclk = u == USART0 ? gd32_apb2_hz() : gd32_apb1_hz();
		u->CTL0 = 0;
		u->BAUD = (pclk + cfg->baud / 2u) / cfg->baud;	// 16x oversampling: integer and fraction at once
		u->CTL1 = 0;
		u->CTL2 = 0;
		(void)u->STAT0;
		(void)u->DATA;
		u->CTL0 = USART_CTL0_UEN | USART_CTL0_REN | USART_CTL0_RBNEIE;
		sys.line = cfg->setup_n != 0;
		if (sys.line) {
			tx_on();
		}
		NVIC_SetPriority(cfg->irq, GPS_IRQ_PRIORITY);
		NVIC_EnableIRQ(cfg->irq);
	} else {
		NVIC_DisableIRQ(cfg->irq);
		if (sys.line) {
			// After the last character has left (TC): a set-up sent just before would otherwise be cut off
			while ((u->STAT0 & USART_STAT0_TC) == 0) {
				vTaskDelay(1);
			}
			gd32_pin_in(cfg->tx_port, cfg->tx_pin, GD32_PULL_NONE);
		}
		set_up = false;		// the module forgets an unsaved set-up with its supply
		sys = (gps_systems_t){ 0 };
		u->CTL0 = 0;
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
#if CONFIG_GPS && CONFIG_BENCH_DIAG
	uint8_t which = systems;
	switch (gps_systems_step(&sys, cfg->systems, which, s, len)) {
	case GPS_SYSTEMS_LINE: tx_on(); break;
	case GPS_SYSTEMS_SEND: gps_setup_send(cfg->systems[which - 1u].send, tx_byte); break;
	default: break;
	}
#endif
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
	// Powered here, not in gd32_gps_init: the board's power switch may need the RTOS or a part the radio sets up
	// later. The listen time starts with it
	gps_rx_init(&rx, hal_millis(), cfg->listen_ms);
	gps_on(true);
	running = true;
	// Above the start-up from here (gps_rx_starting). Not with a set-up to send: it goes out on the module's first
	// matching line, and at the start's pace the module is past its greeting by then
	bool starting = cfg->setup_n == 0;	// until the start-up task lowers itself, the listen time at most
	if (starting) {
		vTaskPrioritySet(NULL, GPS_START_PRIORITY);
	}
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(GPS_POLL_MS));
		if (starting && (uxTaskPriorityGet(starter) <= GPS_TASK_PRIORITY || !gps_rx_starting(&rx, hal_millis()))) {
			starting = false;
			vTaskPrioritySet(NULL, GPS_TASK_PRIORITY);
		}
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

void gd32_gps_init(const gd32_gps_cfg_t *c)
{
	cfg = c;
	present = false;
	gd32_pin_in(c->rx_port, c->rx_pin, GD32_PULL_NONE);
	starter = xTaskGetCurrentTaskHandle();
	if (task == NULL) {
		RTOS_TASK(gps_task, "gps", GPS_TASK_STACK, NULL, GPS_TASK_PRIORITY, &task);
	}
}

bool gd32_gps_present(void)
{
	return present;
}

void gd32_gps_enable(bool on)
{
	want = on;
}

bool gd32_gps_running(void)
{
	return running;
}

void gd32_gps_counts(uint32_t *good, uint32_t *bad, uint32_t *bytes)
{
	gps_rx_counts(&rx, good, bad, bytes);
}

#if CONFIG_BENCH_DIAG
static void gps_errors(uint32_t *lines, uint32_t *uart, uint32_t *dropped)
{
	gps_rx_errors(&rx, lines, uart, dropped);
}
#endif

#define GPS_HOOKS \
	.present = gd32_gps_present, \
	.enable = gd32_gps_enable, \
	.running = gd32_gps_running, \
	.counts = gd32_gps_counts

const hal_gps_t gd32_gps = {
	GPS_HOOKS,
#if CONFIG_BENCH_DIAG
	.errors = gps_errors,
#endif
};
#if CONFIG_GPS && CONFIG_BENCH_DIAG
static void gps_systems(uint8_t which)
{
	systems = which;
}

const hal_gps_t gd32_gps_systems = { GPS_HOOKS, .errors = gps_errors, .systems = gps_systems };
#endif
