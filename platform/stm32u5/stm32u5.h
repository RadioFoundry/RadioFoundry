// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 register map: ST's CMSIS device header (third_party/cmsis-device-u5) for the registers, their bits, the
// interrupt numbers and the Cortex-M33 core, plus the few things the platform adds. With TrustZone off (option bit
// TZEN 0) the core runs non-secure, and the header's plain names are the non-secure aliases
#ifndef PLATFORM_STM32U5_REGS_H
#define PLATFORM_STM32U5_REGS_H

#include <stdint.h>
#include "stm32u5xx.h"

// Interrupts the part has: the last is LSECSSD_IRQn (125)
#define U5_IRQ_COUNT		126u
#define U5_FLASH_BASE		0x08000000u
#define U5_SRAM_BASE		0x20000000u
// The flash size in KB, from the device's own word
#define U5_FLASH_SIZE_KB	((uint32_t)*(volatile const uint16_t *)FLASHSIZE_BASE)

// A GPIO port's index (A = 0): the ports are 0x400 apart
#define U5_GPIO_INDEX(p)	((uint32_t)(((uintptr_t)(p) - GPIOA_BASE) >> 10))

#endif
