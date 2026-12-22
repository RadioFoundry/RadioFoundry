// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32F4 side of the shared HR_C6000 / HR_C5000 host glue (platform/cortexm/hrc/hrc_port.h lists what this
// gives): the three interrupt lines on pins 0-2 of one port (EXTI0-2), the configuration port on GPIO, the voice port
// on an SPI, and the PCM stream on I2S3 with DMA1 streams 0 (receive) and 5 (send). The set-up is in hrc_mcu.c.
#ifndef HRC_MCU_H
#define HRC_MCU_H

#include <stdint.h>
#include <stdbool.h>
#include "platform.h"
#include "FreeRTOS.h"

typedef GPIO_TypeDef hrc_gpio_t;
typedef SPI_TypeDef hrc_spi_t;

// --- The interrupt lines: pins 0, 1, 2 of the board's port ---

#define HRC_INT_TS		GPIO_PIN_0
#define HRC_INT_SYS		GPIO_PIN_1
#define HRC_INT_RFTX		GPIO_PIN_2
#define HRC_TS_IRQn		EXTI0_IRQn
#define HRC_SYS_IRQn		EXTI1_IRQn
#define HRC_RFTX_IRQn		EXTI2_IRQn
#define HRC_TS_IRQHandler	EXTI0_IRQHandler
#define HRC_SYS_IRQHandler	EXTI1_IRQHandler
#define HRC_RFTX_IRQHandler	EXTI2_IRQHandler
// No peripheral source on these radios: pended by the timeslot ISR for the tick's body
#define HRC_TS_BODY_IRQn	RCC_IRQn
#define HRC_TS_BODY_IRQHandler	RCC_IRQHandler

static inline __attribute__((always_inline)) void hrc_port_int_clear(uint32_t lines)
{
	EXTI->PR = lines;
}

static inline __attribute__((always_inline)) bool hrc_port_int_pending(uint32_t lines)
{
	return (EXTI->PR & lines) != 0;
}

static inline __attribute__((always_inline)) bool hrc_port_line_low(const hrc_gpio_t *port, uint32_t line)
{
	return (port->IDR & line) == 0;
}

// EXTI0-2 are IRQs 6-8: one NVIC word, adjacent bits
static inline uint32_t hrc_port_nvic_lines(volatile uint32_t *reg)
{
	return (reg[0] >> EXTI0_IRQn) & 7u;
}

static inline void hrc_port_lost_words(const hrc_gpio_t *port, uint32_t w[3])
{
	w[0] = EXTI->PR;
	w[1] = port->IDR;
	w[2] = hrc_port_nvic_lines(NVIC->ISER) | hrc_port_nvic_lines(NVIC->ISPR) << 8 |
	       hrc_port_nvic_lines(NVIC->IABR) << 16;
}

// --- The configuration port's lines and the voice port's SPI ---

static inline void hrc_port_pin_set(hrc_gpio_t *port, uint16_t pin, bool level)
{
	port->BSRR = level ? pin : (uint32_t)pin << 16;
}

static inline bool hrc_port_pin_get(const hrc_gpio_t *port, uint16_t pin)
{
	return (port->IDR & pin) != 0;
}

// About 110 ns at 72 MHz on top of the GPIO writes, keeping the clock near the 1-2 MHz the chip is known to take
static inline void hrc_port_bus_delay(void)
{
	__NOP(); __NOP(); __NOP(); __NOP(); __NOP(); __NOP(); __NOP(); __NOP();
}

static inline bool hrc_port_voice_xfer(hrc_spi_t *spi, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return stm32_spi_xfer(spi, tx, rx, len);
}

// --- The PCM stream: SPI3 receives on DMA1 stream 0, I2S3ext sends on stream 5 ---

#define HRC_PCM_IRQn		DMA1_Stream0_IRQn
#define HRC_PCM_IRQHandler	DMA1_Stream0_IRQHandler
// Main SRAM, the default: the DMA controllers can't reach the CCM. No data cache
#define HRC_DMA_RAM
#define HRC_DMA_ALIGN		4
#define HRC_DMA_RAM_OK(p)	configASSERT(((uintptr_t)(p) >> 24) == 0x20u)

static inline __attribute__((always_inline)) uint8_t hrc_port_pcm_take(void)
{
	uint32_t isr = DMA1->LISR;
	DMA1->LIFCR = isr & (DMA_LISR_HTIF0 | DMA_LISR_TCIF0 | DMA_LISR_TEIF0 | DMA_LISR_DMEIF0 | DMA_LISR_FEIF0);
	uint8_t done = 0;
	if (isr & DMA_LISR_HTIF0) {
		done |= 1;
	}
	if (isr & DMA_LISR_TCIF0) {
		done |= 2;
	}
	return done;
}

static inline __attribute__((always_inline)) uint32_t hrc_port_pcm_left(void)
{
	return DMA1_Stream0->NDTR;
}

static inline __attribute__((always_inline)) void hrc_port_pcm_rx_sync(const void *p, uint32_t bytes)
{
	(void)p;
	(void)bytes;
}

static inline __attribute__((always_inline)) void hrc_port_pcm_tx_sync(const void *p, uint32_t bytes)
{
	(void)p;
	(void)bytes;
}

#endif
