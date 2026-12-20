// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A USART for a board's simple serial device (a Bluetooth module): 8N1, transmit on when asked. It receives a byte at
// a time from its receive interrupt (the board's handler calls u5_uart_take). The board sets its pins and owns the
// interrupt handlers. The GPS receiver has its own driver (gps_uart/). Every USART's kernel clock is its bus clock
// (the reset default), which is the core clock here (clock.c)
#include "platform.h"

#define RX_ERRORS	(USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE)
#define RX_ERRORS_CLR	(USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF)

// USART1 is on APB2, the others on APB1
static void clock_on(USART_TypeDef *u, bool on)
{
	volatile uint32_t *en = u == USART1 ? &RCC->APB2ENR : &RCC->APB1ENR1;
	uint32_t bit = u == USART1 ? RCC_APB2ENR_USART1EN : u == USART2 ? RCC_APB1ENR1_USART2EN :
		       u == USART3 ? RCC_APB1ENR1_USART3EN : u == UART4 ? RCC_APB1ENR1_UART4EN : RCC_APB1ENR1_UART5EN;
	if (on) {
		*en |= bit;
	} else {
		*en &= ~bit;
	}
	(void)*en;
}

void u5_uart_start(USART_TypeDef *u, uint32_t baud, bool tx)
{
	clock_on(u, true);
	u->CR1 = 0;
	u->PRESC = 0;
	u->BRR = (u5_pclk_hz() + baud / 2u) / baud;	// oversampling by 16: the plain clock / baud divider
	u->CR2 = 0;
	u->CR3 = 0;
	u->ICR = RX_ERRORS_CLR;
	(void)u->RDR;
	// The 8-byte receive FIFO (set while the USART is off): a byte waits there while a higher interrupt runs, where
	// without it the next one overran after one byte time (87 us at 115200). The receive interrupt stays pending until
	// the FIFO is empty, so the handler still takes a byte per call
	u->CR1 = USART_CR1_FIFOEN;
	u->CR1 = USART_CR1_FIFOEN | USART_CR1_UE | USART_CR1_RE | USART_CR1_RXNEIE_RXFNEIE | (tx ? USART_CR1_TE : 0u);
}

void u5_uart_stop(USART_TypeDef *u)
{
	u->CR1 = 0;
	clock_on(u, false);
}

// Unlike the STM32F4's, reading the data doesn't clear the error flags: ICR does
int32_t u5_uart_take(USART_TypeDef *u)
{
	uint32_t st = u->ISR;
	uint8_t c = (uint8_t)u->RDR;
	if (st & RX_ERRORS) {
		u->ICR = RX_ERRORS_CLR;
		return U5_UART_ERROR;
	}
	return (st & USART_ISR_RXNE_RXFNE) ? (int32_t)c : U5_UART_NONE;
}

void u5_uart_put(USART_TypeDef *u, uint8_t c)
{
	while ((u->ISR & USART_ISR_TXE_TXFNF) == 0) {
	}
	u->TDR = c;
}
