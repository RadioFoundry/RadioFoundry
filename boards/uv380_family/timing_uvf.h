// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family bus and timer timings that must not move with the clock profile (display_uvf.c, audio_uvf.c; the
// backlight's are in backlight_uvf.h). Pure, so the host tests check them at every profile (tests/uvfTimingTest.c).
#ifndef TIMING_UVF_H
#define TIMING_UVF_H

// The LCD's FSMC write phases as times (clock_math.h stm32_fsmc_btr): address setup 2, NWE low 4 and turnaround 1 HCLK
// cycles at 72 MHz (27.8, 55.6 and 13.9 ns), the timing the panels are qualified with. Whole nanoseconds just under
// those, so 72 MHz gives exactly 2 / 4 / 1 and 144 MHz exactly twice that
#define UVF_LCD_ADDSET_NS	27u
#define UVF_LCD_DATAST_NS	55u
#define UVF_LCD_BUSTURN_NS	13u

// TIM8 (PC8's PWM audio and probe tones) counts at 72 MHz at any profile: its prescaler divides the APB2 timer clock
// down to it, so the 72 kHz carrier (1000 counts), duty tables and DMA cadence don't change
#define UVF_PWM_COUNT_HZ	72000000u

#endif
