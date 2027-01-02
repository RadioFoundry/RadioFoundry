// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include "sct_board.h"
#include "sct_ident.h"
#include "hal_time.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#include "sct_air.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"

#define BOOT_POLL_MS		10

static const sct_board_t *brd;
static SemaphoreHandle_t lock;
static SemaphoreHandle_t field_mutex;
static volatile bool boot_done;		// the first boot has ended, either way (sct_board_task)
static volatile bool booted;		// false again while a boot runs
static volatile uint8_t boot_result = SCT_BOOT_SILENT;
static UBaseType_t task_priority;	// the modem task's own, back after a restart's boot
static TaskHandle_t field_task;		// the task in sct_board_field_io
#if CONFIG_AIR
static SemaphoreHandle_t air_lock;	// the air modes' poll (sct_board_air_task)
#endif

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
	// The boot takes seconds: below the radio task, the screen and the debug link, which run meanwhile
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
	// The first boot at the task's own priority: its wait for each answer sleeps between reads
	// (sct_host.c), so the storage mount and the codeplug read run meanwhile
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
	lock = RTOS_RECURSIVE_MUTEX();
	field_mutex = RTOS_MUTEX();
#if CONFIG_AIR
	air_lock = RTOS_RECURSIVE_MUTEX();
#endif
	sct_ident_init(b->ident);
	if (b->ident_word != 0) {
		sct_ident_word(b->ident_word, b->ident_word_ok);
	}
}

const sct_board_t *sct_board_get(void)
{
	return brd;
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
	field_task = xTaskGetCurrentTaskHandle();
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
	field_task = NULL;
	xSemaphoreGive(field_mutex);
	return res;
}

bool sct_board_field_sending(void)
{
	return field_task != NULL && xTaskGetCurrentTaskHandle() == field_task;
}

bool sct_board_chip_reg(uint8_t chip, uint8_t pg, uint8_t reg, uint32_t *val, bool write)
{
	if (chip == SCT_BOARD_CHIP && pg == SCT_BOARD_LOG_PAGE) {
		if (write && (*val > 1u || !sct_dmr_report_log(reg, *val != 0))) {
			return false;
		}
		*val = sct_dmr_report_logged(reg);
		return true;
	}
	if (chip == SCT_BOARD_CHIP) {
		return sct_board_field(pg, reg, val, write);
	}
	if (chip == SCT_BOARD_CHIP_OPTION) {
		if (pg != 0 || *val > 0xFFu) {
			return false;
		}
		uint8_t b = (uint8_t)*val;

		if (!sct_dmr_call_option(reg, &b, write)) {
			return false;
		}
		*val = b;
		return true;
	}
	return false;
}

int sct_board_chip_reg_bytes(uint8_t chip, uint8_t pg, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			     uint8_t cap)
{
	if (chip != SCT_BOARD_CHIP || pg == SCT_BOARD_LOG_PAGE) {
		return -1;
	}
	return sct_board_field_io(pg, reg, data, n, n == 0, out, cap);
}

#if CONFIG_IMBE
static TaskHandle_t vocoder;

void sct_board_vocoder_task(void *arg)
{
	(void)arg;
	vocoder = xTaskGetCurrentTaskHandle();
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		sct_dmr_pcm_run();
	}
}

void sct_board_pcm_wake(void *ctx)
{
	(void)ctx;
	if (vocoder != NULL) {
		xTaskNotifyGive(vocoder);
	}
}

void sct_board_pcm_wait(void *ctx)
{
	(void)ctx;
	while (sct_dmr_pcm_busy()) {
		vTaskDelay(1);
	}
}
#endif

#if CONFIG_AIR
#define AIR_IDLE_MS	20	// no session open: how often to look again


void sct_board_air_task(void *arg)
{
	(void)arg;
	for (;;) {
		bool open = air_tap_poll();

		open = sct_air_poll() || open;
		vTaskDelay(pdMS_TO_TICKS(open ? brd->poll_ms : AIR_IDLE_MS));
	}
}

void sct_board_air_lock(void)
{
	if (air_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(air_lock, portMAX_DELAY);
	}
}

void sct_board_air_unlock(void)
{
	if (air_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(air_lock);
	}
}

bool sct_board_ring_start(uint16_t sym_rate, uint16_t gain, const air_sync_t *lead)
{
	if (brd->ring == NULL || !booted) {
		return false;
	}
	sct_board_lock(NULL);
	bool ok = sct_dmr_raw_rx(true, brd->port->rx_ready);
	if (ok) {
		sct_ring_align(brd->ring, lead != NULL ? lead->syms : NULL, lead != NULL ? lead->nsyms : 0u,
			       lead != NULL ? lead->max_errs : 0u,
			       lead != NULL && lead->frame_at > 0 ? (uint8_t)(lead->nsyms - lead->frame_at) : 0xFFu);
		sct_ring_start(brd->ring, brd->ring_dibits, brd->ring_size, sym_rate, gain);
	} else {
		(void)sct_dmr_raw_rx(false, 0);	// the engine's flag is set before the send: cleared, as ring_stop does
	}
	sct_board_unlock(NULL);
	return ok;
}

void sct_board_ring_stop(void)
{
	if (brd->ring == NULL) {
		return;
	}
	sct_board_lock(NULL);
	sct_ring_stop(brd->ring);
	// Always: the engine's flag must clear even while the chip boots (the send is refused then), else its later PCM
	// stops and play ends put the chip back in the ring's receive
	(void)sct_dmr_raw_rx(false, 0);
	sct_board_unlock(NULL);
}

// Under the link's lock: the modem task's poll fills the ring
uint16_t sct_board_ring_read(uint8_t *dibits, uint16_t max, uint32_t *t_us)
{
	sct_board_lock(NULL);
	*t_us = sct_ring_time_us(brd->ring);
	uint16_t n = sct_ring_read(brd->ring, dibits, max);
	sct_board_unlock(NULL);
	return n;
}

void sct_board_ring_flush(void)
{
	sct_board_lock(NULL);
	sct_ring_flush(brd->ring);
	sct_board_unlock(NULL);
}
#endif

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

// ---- A chip on SPI ----
#if defined(MCU_SPI_MASTER)

#define RESET_STEP_MS		100
#define RESET_SETTLE_MS		1500	// after the reset, the longest wait for HOBI
#define RESET_READY_MS		10u	// after HOBI, before the greeting is read
#define KICK_MS			20u
#define APP_SETTLE_MS		200u	// the application's start, before its first packets: proven with this wait
#define BYTE_PAUSE_US		100u

static const sct_spi_pins_t *spi_pins;

static void pin_write(sct_pin_t p, bool level)
{
	mcu_pin_write(p.port, p.pin, level);
}

static void spi_select(bool active)
{
	pin_write(spi_pins->nss, !active);
}

// Blocks go by DMA while the task sleeps where the platform has it (short ones and anything before the scheduler on
// the CPU)
static bool spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return mcu_spi_xfer_dma(spi_pins->spi, tx, rx, len);
}

static bool data_waiting(void)
{
	return mcu_pin_read(spi_pins->hobi.port, spi_pins->hobi.pin);
}

static bool packet_waiting(void)
{
	return mcu_pin_read(spi_pins->ready2.port, spi_pins->ready2.pin);
}

static void byte_pause(void)
{
	hal_delay_us(BYTE_PAUSE_US);
}

static const spi_bus_t spi_bus = { .select = spi_select, .xfer = spi_xfer };

void sct_spi_board_link(sct_spi_t *link, const sct_spi_pins_t *pins)
{
	spi_pins = pins;
	link->bus = &spi_bus;
	link->data_waiting = data_waiting;
	link->packet_waiting = packet_waiting;	// once the application runs, a packet is framed by this line (sct_spi.h)
	link->pause = byte_pause;
}

void sct_spi_board_reset(void *ctx)
{
	const sct_spi_pins_t *p = spi_pins;

	mcu_pin_out(p->reset.port, p->reset.pin, false, false);
	mcu_pin_out(p->power.port, p->power.pin, true, false);
	mcu_pin_af(p->sck.port, p->sck.pin, p->af, false);
	mcu_pin_af(p->mosi.port, p->mosi.pin, p->af, false);
	mcu_pin_rx(p->miso.port, p->miso.pin, p->af, MCU_PULL_NONE);
	uint32_t hz = mcu_spi_master_init(p->spi, false, false, p->max_hz);	// mode 0
	mcu_spi_gap(p->spi, SCT_SPI_GAP_CLOCKS(hz));	// 7 at 2 MHz
	mcu_pin_out(p->nss.port, p->nss.pin, true, false);
	sct_spi_reset((sct_spi_t *)ctx);
	mcu_pin_out(p->int0.port, p->int0.pin, false, false);
	mcu_pin_out(p->nmi.port, p->nmi.pin, false, false);
	mcu_pin_in(p->hobi.port, p->hobi.pin, MCU_PULL_DOWN);	// an undriven line reads "nothing waiting"
	mcu_pin_in(p->ready2.port, p->ready2.pin, MCU_PULL_DOWN);	// the packet line, the same
	hal_delay_ms(RESET_STEP_MS);
	pin_write(p->reset, true);
	hal_delay_ms(RESET_STEP_MS);
	pin_write(p->reset, false);
	hal_delay_ms(RESET_STEP_MS);
	pin_write(p->reset, true);
	// The boot ROM raises HOBI once its greeting is waiting, a few ms after the reset; RESET_SETTLE_MS is the limit
	uint32_t t0 = hal_millis();
	while (!mcu_pin_read(p->hobi.port, p->hobi.pin) && hal_millis() - t0 < RESET_SETTLE_MS)
		hal_delay_ms(1);
	hal_delay_ms(RESET_READY_MS);
}

void sct_spi_board_kick(void *ctx)
{
	(void)ctx;
	pin_write(spi_pins->nmi, true);
	hal_delay_ms(KICK_MS);
	pin_write(spi_pins->nmi, false);
}

void sct_spi_board_started(void *ctx)
{
	((sct_spi_t *)ctx)->framed = true;
	hal_delay_ms(APP_SETTLE_MS);
}
#endif
