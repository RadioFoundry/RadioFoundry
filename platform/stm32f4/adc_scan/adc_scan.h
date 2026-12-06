// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ADC1 continuous scan into a circular DMA buffer (DMA2 Stream0 channel 0), shared by the STM32F4 boards that read slow
// analog sources (battery or supply divider, RSSI, noise, keypad ladders): a reading is the average of one rank over the
// buffered scans, with no interrupt and no locking. A board adds platform/stm32f4/adc_scan to BOARD_DIRS, sets its pins
// to analog mode, and keeps the buffer (n * n_scans words) in main SRAM. ADC->CCR gets PCLK2 / 8 and the temperature
// sensor and VREFINT (IN16, IN17) switched on, so either may be a rank.
#ifndef STM32_ADC_SCAN_H
#define STM32_ADC_SCAN_H

#include <stdint.h>
#include <stdbool.h>
#include "platform.h"

// Start the scan of n channels (rank order) into buffer, n_scans scans deep. False when buffer isn't in main SRAM (the
// DMA can't reach the CCM), or n is 0 or over 16
bool stm32_adc1_scan_start(const uint8_t *channels, uint8_t n, volatile uint16_t *buffer, uint16_t n_scans);
// The average of one rank over the buffered scans (raw 12-bit), 0 before the scan starts; restarts the converter after
// an overrun
uint16_t stm32_adc1_scan_avg(uint8_t rank);

#endif
