// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01's data flash (flash_bt01.h)
#include <string.h>
#include "platform.h"
#include "fmc.h"
#include "flash_bt01.h"
#include "hw.h"
#include "app/rtos_static.h"
#include "FreeRTOS.h"
#include "task.h"

#define FLASH_TASK_STACK	128	// words
#define FLASH_TASK_PRIORITY	1	// below the mic's (app_bt01.c)

static TaskHandle_t task;
static uint32_t erase_at;
static volatile bool erasing;
static bool erase_ok;

static void flash_task(void *arg)
{
	(void)arg;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		erase_ok = fmc_erase(erase_at);
		__DMB();
		erasing = false;
	}
}

void flash2_init(void)
{
	fmc_init(GD32_FLASH_SIZE_KB);
	RTOS_TASK(flash_task, "flash", FLASH_TASK_STACK, NULL, FLASH_TASK_PRIORITY, &task);
}

const void *flash2_at(uint32_t a)
{
	return (const void *)(uintptr_t)a;
}

bool flash2_erase_busy(void)
{
	return erasing;
}

void flash2_settle(void)
{
	while (erasing) {
		delay_ms(1);
	}
}

void flash2_erase_start(uint32_t a)
{
	flash2_settle();
	if (a < MCACHE_BASE || a >= SETTINGS_END || (a & (FLASH_SECTOR - 1u)) != 0u) {
		return;		// never anything but the mic's own data
	}
	erase_at = a;
	erasing = true;
	xTaskNotifyGive(task);
}

bool flash2_erase(uint32_t a)
{
	flash2_erase_start(a);
	flash2_settle();
	return erase_ok;
}

bool flash2_program(uint32_t a, const uint32_t *w, unsigned n)
{
	flash2_settle();
	if (a < MCACHE_BASE || a + 4u * n > SETTINGS_END) {
		return false;
	}
	return fmc_program(a, w, n) && memcmp((const void *)(uintptr_t)a, w, 4u * n) == 0;
}
