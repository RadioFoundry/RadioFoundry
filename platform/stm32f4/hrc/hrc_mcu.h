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

// The bit keeps the 72 MHz waveform at any clock profile (docs/spec/hardware-dm1701.md 1.2.1). At 72 MHz each half
// bit is 8 NOPs (111 ns) plus the GPIO writes, the MISO read and the loop and call overhead, keeping the clock near
// the 1-2 MHz the chip is known to take. That overhead is a fixed number of CPU cycles, so at a faster clock only
// scaling the NOPs would shorten every phase. BUS_STEP_CYCLES is the most non-NOP cycles between two pin events in
// a bit (clock high: after the clock rises, the loop tail, the call and return and the next MOSI write), counted
// from the cfg_byte disassembly with a 3-cycle pipeline refill per branch. The NOPs then make every phase at least
// its 72 MHz length: exactly 8 at 72, 46 at 144 (a slower fallback clock only makes it longer)
#define BUS_BASE_MHZ		72u
#define BUS_BASE_NOPS		8u
#define BUS_STEP_CYCLES		30u
#define BUS_DELAY_NOPS		(((BUS_STEP_CYCLES + BUS_BASE_NOPS) * STM32_SYSCLK_MHZ + BUS_BASE_MHZ - 1u) / \
				 BUS_BASE_MHZ - BUS_STEP_CYCLES)
_Static_assert(BUS_DELAY_NOPS >= BUS_BASE_NOPS, "the HR_C6000 bus runs only at 72 MHz or faster");

static inline void hrc_port_bus_delay(void)
{
	__asm volatile (".rept %c0\n\tnop\n\t.endr" : : "i" (BUS_DELAY_NOPS) : "memory");
}

// Around a transfer's start. Above 72 MHz the call overhead there halves too, so one more delay keeps chip select high
// between two transfers and low before the first clock at least as long as at 72 (nothing at 72)
static inline void hrc_port_bus_select_delay(void)
{
#if STM32_SYSCLK_MHZ > BUS_BASE_MHZ
	hrc_port_bus_delay();
#endif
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
