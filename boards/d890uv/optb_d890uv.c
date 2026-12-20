// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV option board on UART4 (PC10 TX, PC11 RX, 115200 8N1): the link (drivers/optboard/optb_link.h)
// for the board's APRS receiver and the Bluetooth module behind the board. The receive interrupt fills a ring and the
// transmit interrupt drains another, so no caller waits on the UART. Two tasks use the link (the radio task for APRS,
// the input task for Bluetooth): a lock keeps them apart
#include "d890uv.h"
#include "config.h"

#if CONFIG_APRS_RX || CONFIG_BT
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "optboard/optb_link.h"

#define BAUD			115200u
#define PIN_AF			8u
// 512 bytes: two packets' frames; drained at every call
#define RING_LEN		512u
// One module text frame (260 bytes) and an acknowledgment, so the key scan never waits on a Bluetooth send; a longer
// send waits on the interrupt for room (a frame takes 23 ms at 115200 baud). Without Bluetooth only acknowledgments
#if CONFIG_BT
#define TX_LEN			272u
#else
#define TX_LEN			16u
#endif

static volatile uint8_t ring[RING_LEN];
static volatile uint16_t head;		// written by the interrupt
static uint16_t tail;
static uint8_t tx[TX_LEN];
static volatile uint16_t tx_head;	// written by the senders
static volatile uint16_t tx_tail;	// written by the interrupt
static bool started;
static optb_link_t link;
static SemaphoreHandle_t lock;

void MCU_UART4_HANDLER(void)
{
	if ((MCU_UART4->CR1 & USART_CR1_TXEIE_TXFNFIE) != 0u) {
		while (tx_tail != tx_head && (MCU_UART4->ISR & USART_ISR_TXE_TXFNF) != 0u) {
			MCU_UART4->TDR = tx[tx_tail];
			tx_tail = (uint16_t)((tx_tail + 1u) % TX_LEN);
		}
		if (tx_tail == tx_head) {
			MCU_UART4->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
		}
	}
	uint32_t isr = MCU_UART4->ISR;
	if ((isr & (USART_ISR_RXNE_RXFNE | USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE)) == 0u) {
		return;		// a transmit interrupt only
	}
	int32_t c = mcu_uart_take(MCU_UART4);
	if (c >= 0) {
		uint16_t h = head;
		if ((uint16_t)(h + 1u) % RING_LEN != tail) {
			ring[h] = (uint8_t)c;
			head = (uint16_t)(h + 1u) % RING_LEN;
		}
	}
}

// Into the transmit ring (under the lock); a full ring waits for the interrupt to make room
static void send(const uint8_t *p, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		uint16_t next = (uint16_t)((tx_head + 1u) % TX_LEN);
		while (next == tx_tail) {
			MCU_UART4->CR1 |= USART_CR1_TXEIE_TXFNFIE;
		}
		tx[tx_head] = p[i];
		tx_head = next;
	}
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	MCU_UART4->CR1 |= USART_CR1_TXEIE_TXFNFIE;
	NVIC_EnableIRQ(MCU_UART4_IRQn);
}

static void take(void)
{
	xSemaphoreTake(lock, portMAX_DELAY);
}

static void give(void)
{
	xSemaphoreGive(lock);
}

static void poll(void)
{
	uint32_t now = hal_millis();
	while (tail != head) {
		optb_rx_byte(&link, ring[tail], now);
		tail = (uint16_t)(tail + 1u) % RING_LEN;
	}
	optb_poll(&link, now);
}

void d890uv_optb_init(void)
{
	lock = xSemaphoreCreateMutex();
	configASSERT(lock != NULL);
	optb_init(&link, send, "D890");
}

// The UART on, the link started (the hello first); under the lock
static void up(void)
{
	if (!started) {
		mcu_pin_rx(PIN_BT_RX, PIN_AF, MCU_PULL_UP);
		mcu_pin_af(PIN_BT_TX, PIN_AF, false);
		mcu_uart_start(MCU_UART4, BAUD, true);
		NVIC_SetPriority(MCU_UART4_IRQn, 6);
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		started = true;
	}
	optb_start(&link, hal_millis());
}

#if CONFIG_APRS_RX
void d890uv_optb_rx_on(bool on)
{
	take();
	if (started || on) {
		if (on) {
			up();
		}
		poll();
		optb_aprs_rx(&link, on, hal_millis());
	}
	give();
}

bool d890uv_optb_absent(void)
{
	return started && optb_presence(&link) == OPTB_ABSENT;
}

uint16_t d890uv_optb_frame(const uint8_t **frame)
{
	uint16_t n = 0;
	take();
	if (started) {
		poll();
		n = optb_packet(&link, frame);
	}
	give();
	return n;
}
#endif

#if CONFIG_BT
void d890uv_optb_start_text(void (*text)(const uint8_t *p, uint16_t n))
{
	take();
	optb_set_text(&link, text);
	up();
	give();
}

void d890uv_optb_service(void)
{
	take();
	if (started) {
		poll();
	}
	give();
}

bool d890uv_optb_send_text(const optb_part_t *parts, uint8_t count)
{
	take();
	bool ok = started && optb_send_text_parts(&link, parts, count);
	give();
	return ok;
}

bool d890uv_optb_ready(void)
{
	return link.setup_done;
}
#endif

const void *d890uv_optb_state(void)
{
	return &link;
}
#endif
