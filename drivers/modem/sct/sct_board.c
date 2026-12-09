// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include "sct_board.h"
#include "sct_ident.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#define BOOT_POLL_MS		10

static const sct_board_t *brd;
static SemaphoreHandle_t lock;
static SemaphoreHandle_t field_mutex;
static volatile bool boot_done;		// the first boot has ended, either way (sct_board_task)
static volatile bool booted;		// false again while a boot runs
static volatile uint8_t boot_result = SCT_BOOT_SILENT;
static UBaseType_t task_priority;	// the modem task's own, back after a restart's boot

bool sct_board_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	if (!booted) {
		return false;	// the chip boots (sct_board_task): its bus belongs to the boot
	}
	return sct_link_send(brd->link, buf, len);
}

bool sct_board_ready(void *ctx)
{
	(void)ctx;
	// The boot takes seconds and runs in sct_board_task, so the screen comes up first: the DMR start waits for its result
	while (!boot_done) {
		vTaskDelay(pdMS_TO_TICKS(BOOT_POLL_MS));
	}
	return booted;
}

void sct_board_lock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(lock, portMAX_DELAY);
	}
}

void sct_board_unlock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(lock);
	}
}

bool sct_board_boot(void)
{
	// Cleared under the lock the engine sends under, so no send is halfway when the boot takes the bus. Only the
	// modem task reads the bus, so no other task can take the boot's answers
	sct_board_lock(NULL);
	booted = false;
	sct_board_unlock(NULL);
	// The boot is a tight bus loop for seconds: at the task's priority it would starve the radio task, the screen and
	// the debug link
	vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
	sct_boot_result_t r = sct_host_boot(brd->link->host, brd->link->rx, brd->boot_timeout_ms);
	vTaskPrioritySet(NULL, task_priority);
	boot_result = (uint8_t)r;
	booted = r == SCT_BOOT_OK || (brd->no_voice_ok && r == SCT_BOOT_NO_VOICE);
	return booted;
}

bool sct_board_booted(void)
{
	return booted;
}

bool sct_board_booting(void)
{
	return !boot_done;
}

uint8_t sct_board_boot_result(void)
{
	return boot_result;
}

// The engine has one field slot, so its users take turns: the debug link's fields (sct_board_field_io) and the
// identity queries (sct_ident.h)
static bool slot_take(void)
{
	return field_mutex != NULL && xSemaphoreTake(field_mutex, 0) == pdTRUE;
}

static void slot_give(void)
{
	xSemaphoreGive(field_mutex);
}

static const sct_ident_slot_t ident_slot = { slot_take, slot_give };

// Out of line: the engine's poll inlined here has a large frame, which the board's hooks (own, each) would stack on
static __attribute__((noinline, hot)) void booted_pass(void)
{
	sct_board_lock(NULL);
	if (brd->poll_pre != NULL) {
		brd->poll_pre();
	}
	sct_link_poll(brd->link);
	if (brd->poll_post != NULL) {
		brd->poll_post();
	}
	sct_board_unlock(NULL);
	sct_dmr_poll(hal_millis());
	sct_ident_step(&ident_slot, hal_millis());
}

__attribute__((hot)) void sct_board_task(void *arg)
{
	(void)arg;
	task_priority = uxTaskPriorityGet(NULL);
	// The first boot at the task's own priority: nothing else needs the CPU yet but the screen's start
	sct_boot_result_t r = sct_host_boot(brd->link->host, brd->link->rx, brd->boot_timeout_ms);
	boot_result = (uint8_t)r;
	booted = r == SCT_BOOT_OK || (brd->no_voice_ok && r == SCT_BOOT_NO_VOICE);
	boot_done = true;
	if (!booted) {
		sct_dmr_restarted(false, hal_millis());	// a fault of its own: restarted like a chip that went silent
	}
	for (;;) {
		if (brd->own != NULL && brd->own()) {
			vTaskDelay(pdMS_TO_TICKS(brd->poll_ms));
			continue;
		}
		// A chip that stopped answering, or whose boot failed, is reset and booted again (docs/spec/modem-sct.md 11).
		// Asked on every pass, booted or not, so a failed restart gets the next one. The engine's lock isn't held:
		// the boot takes seconds, and a call to the engine meanwhile finds booted false
		if (sct_dmr_restart_due(hal_millis())) {
			sct_dmr_restarted(sct_board_boot(), hal_millis());
		}
		if (booted) {
			booted_pass();
		}
		if (brd->each != NULL) {
			brd->each();
		}
		vTaskDelay(pdMS_TO_TICKS(brd->poll_ms));
	}
}

void sct_board_init(const sct_board_t *b)
{
	brd = b;
	sct_dmr_init(b->port);
	lock = xSemaphoreCreateRecursiveMutex();
	field_mutex = xSemaphoreCreateMutex();
	sct_ident_init(b->ident);
	if (b->ident_word != 0) {
		sct_ident_word(b->ident_word, b->ident_word_ok);
	}
}

int sct_board_field_io(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool query, uint8_t *out, uint8_t cap)
{
	uint8_t got = 0;
	int res = -1;
	int flen = (type & SCT_TYPE_CODEC) != 0u ? 1 : sct_field_len(id);	// a codec register takes one value byte

	if (!booted || field_mutex == NULL || (!query && flen >= 0 && flen != n)) {
		return -1;
	}
	if (xSemaphoreTake(field_mutex, pdMS_TO_TICKS(SCT_FIELD_TAKE_MS)) != pdTRUE) {
		return -1;
	}
	if (sct_dmr_field_begin(type, id, data, n, query)) {
		int t;

		for (t = 0; t < SCT_FIELD_WAIT_MS; t += 2) {
			int r = sct_dmr_field_poll(out, cap, &got);

			if (r != 0) {
				res = r < 0 ? -1 : got;
				break;
			}
			vTaskDelay(pdMS_TO_TICKS(2));
		}
		if (t >= SCT_FIELD_WAIT_MS) {
			sct_dmr_field_cancel();
		}
	}
	xSemaphoreGive(field_mutex);
	return res;
}

bool sct_board_field(uint8_t type, uint8_t id, uint32_t *val, bool write)
{
	int len = sct_field_len(id);
	uint8_t d[4];

	if (write) {
		if (len < 0 || len > 4 || (len < 4 && (*val >> (8 * len)) != 0)) {
			return false;
		}
		for (int i = 0; i < len; i++) {
			d[i] = (uint8_t)(*val >> (8 * (len - 1 - i)));
		}
		return sct_board_field_io(type, id, d, (uint8_t)len, false, NULL, 0) == 0;
	}
	int r = sct_board_field_io(type, id, NULL, 0, true, d, sizeof(d));
	if (r < 0) {
		return false;
	}
	*val = 0;
	for (int i = 0; i < r; i++) {
		*val = (*val << 8) | d[i];
	}
	return true;
}

void sct_board_carrier(bool carrier)
{
	if (booted) {
		sct_dmr_carrier(carrier ? brd->port->rx_ready : 0u);
	}
}

bool sct_board_synced(void)
{
	return booted && sct_dmr_synced();
}

