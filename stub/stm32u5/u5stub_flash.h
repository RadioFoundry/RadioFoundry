// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 internal flash erase and program for the flash stub (u5stub_flash.c). The protocol engine
// (stub/common/stubeng.c) has already applied the safety rules; these functions only drive the controller.
#ifndef U5STUB_FLASH_H
#define U5STUB_FLASH_H

#include <stdbool.h>
#include <stdint.h>

void u5flash_init(uint16_t flash_kb);
// Erase the 8 KB page at addr
bool u5flash_erase(uint32_t addr);
// Program n words at addr: whole quad-words (n a multiple of 4, addr 16-byte aligned)
bool u5flash_program(uint32_t addr, const uint32_t *words, uint32_t n);

#endif
