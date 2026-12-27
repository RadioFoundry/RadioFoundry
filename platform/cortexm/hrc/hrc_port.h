// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What a Cortex-M platform gives the shared HR_C6000 / HR_C5000 host glue (platform/cortexm/hrc): the few MCU accesses
// the glue can't make through CMSIS. The platform's hrc/hrc_mcu.h (platform/<platform>/hrc) defines the types, the
// interrupt names and the static inline accesses below; its .c files define the out-of-line set-up functions declared
// here. The inline ones run in the modem and audio interrupts, so they stay inline: no call layer in those paths.
//
// From hrc/hrc_mcu.h:
//   hrc_gpio_t, hrc_spi_t              the GPIO port and SPI peripheral types (board wiring)
//   HRC_INT_TS, HRC_INT_SYS, HRC_INT_RFTX
//                                      the three interrupt lines' masks, one bit each in the pending register and the
//                                      port's input register
//   HRC_TS_IRQn, HRC_SYS_IRQn, HRC_RFTX_IRQn and HRC_TS_IRQHandler, HRC_SYS_IRQHandler, HRC_RFTX_IRQHandler
//                                      each line's own vector (the glue defines the handlers)
//   HRC_TS_BODY_IRQn, HRC_TS_BODY_IRQHandler
//                                      a vector with no source in use, pended by software (an HR_C5000's tick body);
//                                      numbered below HRC_SYS_IRQn, so it runs first when both pend at one priority
//   hrc_port_int_clear(lines)          clear those lines' pending edges
//   hrc_port_int_pending(lines)        true when one of them has an edge pending
//   hrc_port_line_low(port, line)      the line's input is low (asserted)
//   hrc_port_lost_words(port, w[3])    a lost interrupt's record: the pending register, the port's input register,
//                                      the three lines' NVIC enable, pending and active bits (bits 0-2, 8-10, 16-18)
//   hrc_port_pin_set(port, pin, level), hrc_port_pin_get(port, pin), hrc_port_bus_delay()
//                                      the configuration port's bit-banged lines; the delay keeps its clock near 1-2 MHz
//   hrc_port_bus_select_delay()        what a transfer's start needs beyond that delay, before chip select falls and
//                                      before the first clock (a core so fast that the call overhead gets short), else nothing
//   hrc_port_voice_xfer(spi, tx, rx, len)
//                                      one voice port transfer on the SPI, polled (tx NULL: send 0xFF; rx NULL: discard);
//                                      false on a stuck peripheral. The caller masks interrupts
//   HRC_PCM_IRQn, HRC_PCM_IRQHandler   the receive DMA's interrupt (the glue defines the handler)
//   HRC_DMA_RAM, HRC_DMA_ALIGN         section attribute (empty: the default RAM) and alignment of the PCM buffers;
//                                      on a part with a data cache, a whole number of cache lines
//   HRC_DMA_RAM_OK(p)                  assert p is memory the DMA reaches
//   hrc_port_pcm_take()                in the DMA interrupt: its flags cleared, bit 0 the first half received, bit 1
//                                      the second
//   hrc_port_pcm_left()                receive transfers left in the DMA's cycle (halfwords)
//   hrc_port_pcm_rx_sync(p, bytes)     before the CPU reads received PCM (a data cache: invalidate), else nothing
//   hrc_port_pcm_tx_sync(p, bytes)     after the CPU wrote PCM to send (a data cache: clean), else nothing
//
// Interrupt priorities are the glue's (CMSIS NVIC_SetPriority with every priority bit preemptive, as FreeRTOS needs)
#ifndef HRC_PORT_H
#define HRC_PORT_H

#include <stdint.h>
#include <stdbool.h>
#include "hrc/hrc_mcu.h"

struct hrc_ports_cfg;
struct hrc_pcm_cfg;

// The three interrupt lines of port as inputs with a pull-up, each interrupting on its falling edge, left disabled in
// the NVIC (the glue sets the priorities and enables them)
void hrc_port_int_init(hrc_gpio_t *port);

// The configuration port's four lines (chip select and clock high, MOSI low, MISO an input with a pull-up) and the voice
// port's SPI master (clock idle high, data on the first edge, cfg->voice_br) with its chip select high. The voice SPI's
// pins are on their alternate function already (the board's)
void hrc_port_bus_init(const struct hrc_ports_cfg *cfg);

// Once, before the first start: the I2S peripheral, its pins and the DMA, cfg's clock polarity; the DMA interrupt
// stays off (the glue sets its priority and enables it)
void hrc_port_pcm_setup(const struct hrc_pcm_cfg *cfg);
// Circular DMA over rx and tx (words halfwords each, two halves), the I2S on in step with the chip's frame clock (the
// DMA stopped and the buffers ready on entry). False: no clock from the chip, everything stopped again
bool hrc_port_pcm_start(int16_t *rx, int16_t *tx, uint32_t words);
// The I2S and both DMA streams off, their flags cleared
void hrc_port_pcm_stop(void);

#endif
