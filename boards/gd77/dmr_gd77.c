// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 DMR modem: the shared HR_C6000 slot engine (drivers/modem/hrc_common/hrc6000_dmr.c) on the board's four modem
// interrupt lines, the voice port on SPI1 and the deferred event task that calls the DMR stack
// (docs/spec/dmr-modem.md 6, docs/spec/hardware-gd77.md 5.3). The structure is that of boards/dm1701/dmr_dm1701.c; what
// differs is the wiring: all four lines are on port C and share one interrupt, the timeslot line interrupts on both
// edges, and the RF RX line is routed, so the PA comes down when our burst ends instead of at the next slot boundary.
//
// What runs where:
//   PORTC (priority 5)   PTC18 timeslot: retry a skipped RF back-to-receive switch, the engine's slot step
//                        PTC17 system: copy out a received burst (status, page 2 or the voice port), clear the flags
//                        PTC16 RF TX: key our burst (gd77_rf_dmr_switch)
//                        PTC7 RF RX: our burst is over, drive down and back to receive
//   "dmr" task           drains the engine's events into the stack's callback; every 10 ms the watchdog
// Priority 5 is configMAX_SYSCALL, so the handler may notify the task. Task-level engine calls raise BASEPRI to 5 for
// their register work (lock / unlock below), and every configuration port transaction masks to that level too
// (bus_gd77.c), so a handler never lands inside one.
//
// Every pin role here is unverified (hardware-gd77.md 11).
#include <stddef.h>
#include <string.h>
#include "gd77.h"
#include "dmr_gd77.h"
#include "config.h"

#if CONFIG_DMR	// the whole file: DMR only
// The air code: a session (P25, NXDN) or the sample tap alone (the flat receive path, D-STAR)
#define AIR_CODE	(CONFIG_AIR || CONFIG_FM_FLAT)
#include "pins.h"
#include "platform.h"
#include "modem/hrc_common/hrc6000_dmr.h"
#if AIR_CODE
#include "modem/hrc_common/hrc6000_air.h"
#endif
#include "FreeRTOS.h"
#include "task.h"

#define DMR_TASK_PRIORITY	(configMAX_PRIORITIES - 2)
#define DMR_TASK_STACK		512	// words: the stack's callback runs on it
#define DMR_POLL_MS		10
#define MODEM_IRQ_PRIORITY	5	// must stay >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY

// Voice port (V_SPI) on SPI1: mode 1, bus / 5 / 8 (about 1.2 MHz at the 49.152 MHz bus), PTB10 driven as the chip select
static const k22f_dspi_cfg_t vspi_cfg = { .inst = 1, .cpol = false, .cpha = true, .pbr = 2, .br = 3, .dbr = false };

#define MODEM_PINS	(k22f_pin_bit(PIN_C6K_RF_RX) | k22f_pin_bit(PIN_C6K_RF_TX) | k22f_pin_bit(PIN_C6K_SYS) | \
			 k22f_pin_bit(PIN_C6K_SLOT))

static hrc6000_dmr_t eng RFOUNDRY_CPU_RAM;
static TaskHandle_t task;
static volatile bool active;
static volatile bool sys_poke;		// the task saw the system line held low: service it without an edge
static dmr_event_cb_t volatile stack_cb;
static void *volatile stack_ctx;
static struct {
	uint32_t slot_ints, slot_dups, rfrx_ints, voice_errors;
	uint32_t last_slot_us;
	bool have_slot;
} cnt;
#if AIR_CODE
// An air interface session (gd77_air: P25, NXDN, YSF) holds the chip: the modem lines and the task go to it, and its
// state lives in the halted engine's event queue, its soft modem (the FM copy receive) in the engine's transmit state, as on
// the STM32 radios (platform/stm32f4/hrc/dmr_glue.c). No RAM of its own
typedef struct {
	hrc6000_air_t a;
	hrc6000_air_buf_t b;
} __attribute__((may_alias)) air_mem_t;
_Static_assert(sizeof(air_mem_t) <= sizeof(eng.evq), "the air session no longer fits the slot engine's event queue");
#if CONFIG_AIR
#define AIR_SM_ALIGN	(_Alignof(air_softmodem_t))
#define AIR_SM_SPAN	(offsetof(hrc6000_dmr_t, last_hdr) + sizeof(eng.last_hdr) - offsetof(hrc6000_dmr_t, txq))
_Static_assert(offsetof(hrc6000_dmr_t, last_hdr) > offsetof(hrc6000_dmr_t, txq),
	       "last_hdr no longer follows txq in hrc6000_dmr_t");
_Static_assert(sizeof(air_softmodem_t) + AIR_SM_ALIGN - 1u <= AIR_SM_SPAN,
	       "the soft modem no longer fits the slot engine's TX state");
#define AIR_SM \
	((air_softmodem_t *)(void *)(((uintptr_t)(void *)eng.txq + AIR_SM_ALIGN - 1u) & ~(uintptr_t)(AIR_SM_ALIGN - 1u)))
#endif
#define AIR		(&((air_mem_t *)(void *)eng.evq)->a)
static volatile bool air_on;
#if CONFIG_AIR
static air_event_cb_t air_cb;
static void *air_ctx;
#endif
#define AIR_ON()	air_on
#else
#define AIR_ON()	false
#endif

// --- Engine ops ---

static bool in_isr(void)
{
	return __get_IPSR() != 0;
}

// Free-running microseconds from the cycle counter; called at least every 10 ms by the task, so no wrap is missed
static uint32_t now_us(void *ctx)
{
	(void)ctx;
	static uint32_t last_cyc, us, rem;
	UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
	uint32_t c = DWT->CYCCNT;
	uint32_t per_us = SystemCoreClock / 1000000u;
	uint32_t d = (uint32_t)(c - last_cyc) + rem;
	last_cyc = c;
	us += d / per_us;
	rem = d % per_us;
	uint32_t v = us;
	portCLEAR_INTERRUPT_MASK_FROM_ISR(m);
	return v;
}

static UBaseType_t lock_mask;
static uint32_t lock_depth;

static void lock(void *ctx)
{
	(void)ctx;
	UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
	if (lock_depth++ == 0) {
		lock_mask = m;
	}
}

static void unlock(void *ctx)
{
	(void)ctx;
	if (lock_depth > 0 && --lock_depth == 0) {
		portCLEAR_INTERRUPT_MASK_FROM_ISR(lock_mask);
	}
}

static void notify(void *ctx)
{
	(void)ctx;
	if (task == NULL) {
		return;
	}
	if (in_isr()) {
		BaseType_t woken = pdFALSE;
		vTaskNotifyGiveFromISR(task, &woken);
		portYIELD_FROM_ISR(woken);
	} else {
		xTaskNotifyGive(task);
	}
}

// The RF back to receive after our transmission (gd77_dmr_rf_on_rx)
static volatile bool rf_on_rx;

static bool rf(void *ctx, bool tx)
{
	(void)ctx;
	bool ok = gd77_rf_dmr_switch(tx);
	rf_on_rx = !tx && ok;
	return ok;
}

static bool sys_line_low(void *ctx)
{
	(void)ctx;
	return !k22f_pin_read(PIN_C6K_SYS);
}

static const hrc6000_dmr_ops_t ops = {
	.rf = rf, .now_us = now_us, .lock = lock, .unlock = unlock, .notify = notify, .sys_line_low = sys_line_low,
	.ctx = NULL,
};

// --- Voice port ---

static void vspi_select(bool on)
{
	k22f_pin_write(PIN_VSPI_PCS0, !on);
}

// One page 3 frame: 0x03 / 0x83, 0x00, then the data. Atomic with respect to the modem interrupts
bool gd77_vspi_xfer(void *ctx, bool write, uint8_t *buf, uint8_t len)
{
	(void)ctx;
	uint8_t hdr[2] = { write ? 0x03 : 0x83, 0x00 };
	UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
	vspi_select(true);
	bool ok = k22f_dspi_xfer(1, hdr, NULL, sizeof hdr) &&
		  (write ? k22f_dspi_xfer(1, buf, NULL, len) : k22f_dspi_xfer(1, NULL, buf, len));
	vspi_select(false);
	portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
	if (!ok) {
		cnt.voice_errors++;
	}
	return ok;
}

static void vspi_setup(void)
{
	k22f_pin_config(PIN_VSPI_PCS0, K22F_MUX_GPIO | K22F_OUT | K22F_HIGH);	// deselected
	k22f_pin_config(PIN_VSPI_SCK, K22F_MUX(2) | K22F_DRIVE_HIGH);
	k22f_pin_config(PIN_VSPI_SOUT, K22F_MUX(2) | K22F_DRIVE_HIGH);
	k22f_pin_config(PIN_VSPI_SIN, K22F_MUX(2));
	k22f_dspi_init(&vspi_cfg);
}

// --- Interrupts ---

static void irq_setup(void)
{
	k22f_pin_config(PIN_C6K_RF_RX, K22F_MUX_GPIO | K22F_IRQ(PORT_IRQC_FALLING));
	k22f_pin_config(PIN_C6K_RF_TX, K22F_MUX_GPIO | K22F_IRQ(PORT_IRQC_FALLING));
	k22f_pin_config(PIN_C6K_SYS, K22F_MUX_GPIO | K22F_IRQ(PORT_IRQC_FALLING));
	k22f_pin_config(PIN_C6K_SLOT, K22F_MUX_GPIO | K22F_IRQ(PORT_IRQC_EITHER));
	NVIC_SetPriority(PORTC_IRQn, MODEM_IRQ_PRIORITY);
}

static void irq_enable(bool on)
{
	if (on) {
		k22f_port_irq_ack(K22F_PORT_C, MODEM_PINS);
		cnt.have_slot = false;
		NVIC_ClearPendingIRQ(PORTC_IRQn);
		NVIC_EnableIRQ(PORTC_IRQn);
	} else {
		NVIC_DisableIRQ(PORTC_IRQn);
	}
}

// One handler for the four lines; the flags are cleared before the work, so an edge during it comes back. Order:
// the slot boundary first, then a received burst, then the RF lines
void PORTC_IRQHandler(void)
{
	uint32_t pend = k22f_port_irq_pending(K22F_PORT_C) & MODEM_PINS;
	k22f_port_irq_ack(K22F_PORT_C, pend);
	if (sys_poke) {
		sys_poke = false;
		pend |= k22f_pin_bit(PIN_C6K_SYS);
	}
	if (pend & k22f_pin_bit(PIN_C6K_SLOT)) {
		uint32_t t = now_us(NULL);
		cnt.slot_ints++;
		if (gd77_slot_edge_new(t, cnt.last_slot_us, cnt.have_slot)) {
			cnt.last_slot_us = t;
			cnt.have_slot = true;
			gd77_rf_dmr_service();
#if AIR_CODE
			if (air_on) {
				hrc6000_air_isr_timeslot(AIR);
			} else
#endif
			hrc6000_dmr_isr_timeslot(&eng);
		} else {
			cnt.slot_dups++;	// the line's other edge at the same boundary
		}
	}
	if (pend & k22f_pin_bit(PIN_C6K_SYS)) {
#if AIR_CODE
		if (air_on) {
			hrc6000_air_isr_sys(AIR);
		} else
#endif
		hrc6000_dmr_isr_sys(&eng);
	}
	if (pend & k22f_pin_bit(PIN_C6K_RF_TX)) {
#if AIR_CODE
		if (air_on) {
			hrc6000_air_isr_rftx(AIR);
		} else
#endif
		hrc6000_dmr_isr_rftx(&eng);
	}
	if (pend & k22f_pin_bit(PIN_C6K_RF_RX)) {
		cnt.rfrx_ints++;
		// An air transmission is continuous: the PA is keyed once and dropped by the session after its last chunk
		if (!AIR_ON() && gd77_rf_dmr_keyed()) {
			(void)gd77_rf_dmr_switch(false);	// our burst is over; the engine's own drop at the tick finds it done
		}
	}
}

// --- Deferred event task ---

static void dmr_task(void *arg)
{
	(void)arg;
	dmr_event_t ev;
	dmr_burst_t burst;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DMR_POLL_MS));
		if (active) {
			if (!AIR_ON()) {
				hrc6000_dmr_poll(&eng);
			}
			if (!k22f_pin_read(PIN_C6K_SYS)) {
				sys_poke = true;	// a flag still holds the line low: no edge will come
				NVIC_SetPendingIRQ(PORTC_IRQn);
			}
		}
#if AIR_CODE
		if (air_on) {
			hrc6000_air_poll(AIR);	// the engine is halted: nothing of its own to pop
			continue;
		}
#endif
		while (hrc6000_dmr_pop(&eng, &ev, &burst)) {
			dmr_event_cb_t cb = stack_cb;
			if (cb != NULL) {
				cb(&ev, stack_ctx);
			}
		}
	}
}

// --- radio_gd77.c interface ---

hrc_t *gd77_copy_chip(void)
{
#if AIR_CODE
	return air_on && AIR->copy ? eng.dev : NULL;
#else
	return NULL;
#endif
}

void gd77_dmr_board_init(hrc_t *modem)
{
	hrc6000_dmr_init(&eng, modem, &ops);
	vspi_setup();
	irq_setup();
	irq_enable(false);
	if (task == NULL) {
		xTaskCreate(dmr_task, "dmr", DMR_TASK_STACK, NULL, DMR_TASK_PRIORITY, &task);
	}
}

void gd77_dmr_enter(void)
{
	rf_on_rx = false;
#if AIR_CODE
	if (air_on) {
		// Back in DMR under a session (the radio wrote the chip's DMR set-up): its receive set-up again
		active = true;
		irq_enable(true);
		hrc6000_air_rx_restart(AIR);
		return;
	}
#endif
	hrc6000_dmr_run(&eng);
	active = true;
	irq_enable(true);
}

void gd77_dmr_leave(void)
{
	irq_enable(false);
	active = false;
#if AIR_CODE
	if (air_on) {
		hrc6000_air_suspend(AIR);	// a transmission ends (TX_DONE); the engine is halted already
		rf_on_rx = false;
		return;
	}
#endif
	hrc6000_dmr_halt(&eng);
	rf_on_rx = false;	// after the halt: its switch back to RX doesn't count outside DMR
}

bool gd77_dmr_rf_on_rx(void)
{
	return rf_on_rx;
}

void gd77_dmr_rx_restart(void)
{
	rf_on_rx = false;
#if AIR_CODE
	if (air_on) {
		hrc6000_air_rx_restart(AIR);
		return;
	}
#endif
	hrc6000_dmr_rx_restart(&eng);
}

bool gd77_dmr_tx_active(void)
{
#if AIR_CODE
	if (air_on) {
		return active && hrc6000_air_tx_active(AIR);
	}
#endif
	return active && hrc6000_dmr_is_transmitting(&eng);
}

void gd77_dmr_tx_drop(void)
{
	if (!active) {
		return;
	}
#if AIR_CODE
	if (air_on) {
		hrc6000_air_tx_abort(AIR);	// PA off now, TX_DONE to the session, receiving
		return;
	}
#endif
	hrc6000_dmr_halt(&eng);		// PA off now, TX_DONE to the stack, engine off ...
	hrc6000_dmr_run(&eng);		// ... and on again, receiving
}

// --- hal_dmr_modem_t ---

static bool start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx)
{
	if (!active || AIR_ON()) {
		return false;	// the radio is not in DMR mode (or an air session holds the chip) (set_mode(RADIO_MODE_DMR) first)
	}
	hrc6000_dmr_configure(&eng, cfg);
	stack_ctx = ctx;
	__DMB();
	stack_cb = cb;
	return true;
}

static void stop(void)
{
	stack_cb = NULL;
	if (active && hrc6000_dmr_is_transmitting(&eng)) {
		gd77_dmr_tx_drop();
	}
}

static void configure(const dmr_config_t *cfg) { hrc6000_dmr_configure(&eng, cfg); }
static void rx_restart(void) { hrc6000_dmr_rx_restart(&eng); }
static void rx_lock_slot(int8_t ts) { hrc6000_dmr_rx_lock_slot(&eng, ts); }
static bool tx_begin(dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	return active && hrc6000_dmr_tx_begin(&eng, timing, ts, access);
}
static void tx_listen(void) { hrc6000_dmr_tx_listen(&eng); }
static int8_t tx_fill(const dmr_tx_burst_t *b) { return hrc6000_dmr_tx_fill(&eng, b); }
static bool tx_queue(const dmr_tx_burst_t *b) { return hrc6000_dmr_tx_queue(&eng, b); }
static uint8_t tx_queue_space(void) { return hrc6000_dmr_tx_queue_space(&eng); }
static void tx_end(void) { hrc6000_dmr_tx_end(&eng); }
static void tx_abort(void) { hrc6000_dmr_tx_abort(&eng); }
static void set_embedded_lc(const uint8_t lc[9]) { hrc6000_dmr_set_embedded_lc(&eng, lc); }
static void set_cc_filter(int8_t cc) { hrc6000_dmr_set_cc_filter(&eng, cc); }
static bool is_transmitting(void) { return hrc6000_dmr_is_transmitting(&eng); }

// No split duplex roles on this board yet (the BS outbound needs a radio to bring up on): those ops stay NULL
const hal_dmr_modem_t gd77_dmr = {
	.start = start, .stop = stop, .configure = configure, .rx_restart = rx_restart, .rx_lock_slot = rx_lock_slot,
	.tx_begin = tx_begin, .tx_queue = tx_queue, .tx_queue_space = tx_queue_space, .tx_end = tx_end,
	.tx_abort = tx_abort, .set_embedded_lc = set_embedded_lc, .set_cc_filter = set_cc_filter,
	.is_transmitting = is_transmitting, .tx_listen = tx_listen, .tx_fill = tx_fill,
};

#if CONFIG_FM_FLAT
// --- The sample tap (hal_audio_tap_t fm_rx_flat_*, tap_gd77.c): the chip's FM receive RAM in the copy set-up
// (modem-hrc6000.md 10.6), read by the radio task while the slot engine is halted ---

// The driver takes the band only with the soft modem's memory where sessions are built too (the tap never uses it)
#if CONFIG_AIR
#define TAP_SM	AIR_SM
#else
#define TAP_SM	NULL
#endif

static const hal_baseband_t tap_band = {
	.rx_rate_hz = HRC6000_AIR_COPY_HZ, .rx_channels = 1, .rx_lo_hz = HRC6000_AIR_COPY_LO_HZ,
	.rx_hi_hz = HRC6000_AIR_COPY_HI_HZ, .rx_counts_per_khz = HRC6000_AIR_COPY_COUNTS_PER_KHZ,
};

static void sys_line_check(void)
{
	if (!k22f_pin_read(PIN_C6K_SYS)) {
		sys_poke = true;	// a flag left behind holds the line low: no edge will come
		NVIC_SetPendingIRQ(PORTC_IRQn);
	}
}

// The chip in DMR (gd77_flat_rx), no session
bool gd77_tap_start(void)
{
	if (!active || air_on || hrc6000_dmr_is_transmitting(&eng)) {
		return false;
	}
	hrc6000_dmr_halt(&eng);
	lock(NULL);
	eng.evq_tail = eng.evq_head;	// what the engine left is dropped: its queue is the tap's memory now
	hrc6000_air_init(AIR, eng.dev, &ops, &((air_mem_t *)(void *)eng.evq)->b, TAP_SM, &tap_band);
	bool ok = hrc6000_air_tap_start(AIR);
	air_on = ok;
	unlock(NULL);
	if (!ok) {
		hrc6000_dmr_run(&eng);
		return false;
	}
	sys_line_check();
	return true;
}

uint16_t gd77_tap_read(int16_t *buf, uint16_t max)
{
	return air_on ? hrc6000_air_tap_read(AIR, buf, max) : 0;
}

void gd77_tap_stop(void)
{
	if (!air_on || !AIR->tap) {
		return;
	}
	lock(NULL);
	hrc6000_air_tap_stop(AIR, active);
	air_on = false;
	unlock(NULL);
	if (active) {
		hrc6000_dmr_run(&eng);
		sys_line_check();
	}
}

void gd77_tap_stats(uint32_t *halves, uint32_t *overruns, uint32_t *restarts)
{
	bool on = air_on && AIR->tap;
	*halves = on ? AIR->st.halves : 0;
	*overruns = on ? AIR->st.overruns : 0;
	*restarts = on ? AIR->st.copy_restarts : 0;
}
#endif

#if CONFIG_AIR
// --- hal_air_t: the HR_C6000 physical layer mode (hrc6000_air.c, modem-hrc6000.md 10) ---
//
// Receive through the chip's correlator where the profile's 24-symbol sync allows (P25), else through the FM copy and
// the soft modem (NXDN, YSF): the AT1846S gives the HR_C6000 its discriminator in the DMR set-up, as on the other
// AT1846S + HR_C6000 radios where the copy is checked on air. Transmit keys the PA once through the per-burst switch
// (gd77_rf_dmr_switch, armed by the radio's tx() as for DMR) and the session drops it after its last chunk. The decoded
// voice reaches the speaker through the I2S stream, and through the chip's prompt tone FIFO while the FM copy receives
// (audio_gd77.c).
//
// All of it unverified on this radio: every fit carries AIR_FIT_UNTESTED

// The FM copy's band. The copy serves sessions only, which read it inside hrc6000_air.c, so there is no tap to start;
// the soft modem's fit still asks for the two functions: without them a session only transmits
static bool no_tap_start(void)
{
	return false;
}

static uint16_t no_tap_read(int16_t *buf, uint16_t max)
{
	(void)buf;
	(void)max;
	return 0;
}

static const hal_baseband_t copy_band = {
	.rx_rate_hz = HRC6000_AIR_COPY_HZ, .rx_channels = 1, .rx_lo_hz = HRC6000_AIR_COPY_LO_HZ,
	.rx_hi_hz = HRC6000_AIR_COPY_HI_HZ, .rx_counts_per_khz = HRC6000_AIR_COPY_COUNTS_PER_KHZ,
	.rx_start = no_tap_start, .rx_read = no_tap_read,
};

static void air_event(const air_event_t *ev, void *ctx)
{
	(void)ctx;
	air_event_cb_t cb = air_cb;
	if (cb != NULL) {
		cb(ev, air_ctx);
	}
}

static const hrc_chip_t *air_chip(void)
{
	return eng.dev != NULL ? eng.dev->chip : NULL;
}

static uint32_t air_fit(const air_profile_t *p)
{
	uint32_t f = hrc6000_air_fit_tap(p, air_chip(), &copy_band);
	return f != 0 ? f | AIR_FIT_UNTESTED : 0;
}

static bool air_open(const air_profile_t *p, air_event_cb_t cb, void *ctx)
{
	if (!active || air_on || hrc6000_dmr_is_transmitting(&eng) || air_fit(p) == 0) {
		return false;
	}
	air_cb = cb;
	air_ctx = ctx;
	hrc6000_dmr_halt(&eng);
	lock(NULL);
	eng.evq_tail = eng.evq_head;	// what the engine left is dropped: its queue is the session's memory now
	eng.txq_tail = eng.txq_head;
	hrc6000_air_init(AIR, eng.dev, &ops, &((air_mem_t *)(void *)eng.evq)->b, AIR_SM, &copy_band);
	bool ok = hrc6000_air_open(AIR, p, air_event, NULL);
	air_on = ok;
	unlock(NULL);
	if (!ok) {
		eng.txq_head = eng.txq_tail = 0;
		air_cb = NULL;
		hrc6000_dmr_run(&eng);
		return false;
	}
	if (!k22f_pin_read(PIN_C6K_SYS)) {
		sys_poke = true;	// a flag the halted engine left holds the line low
		NVIC_SetPendingIRQ(PORTC_IRQn);
	}
	return true;
}

static void air_close(void)
{
	if (!air_on) {
		return;
	}
	lock(NULL);
	hrc6000_air_close(AIR, active);
	air_on = false;
	eng.txq_head = eng.txq_tail = 0;	// the soft modem's memory is the engine's queue again
	unlock(NULL);
	air_cb = NULL;
	if (active) {
		hrc6000_dmr_run(&eng);
		if (!k22f_pin_read(PIN_C6K_SYS)) {
			sys_poke = true;
			NVIC_SetPendingIRQ(PORTC_IRQn);
		}
	}
}

static void air_rx_restart(void)
{
	if (air_on) {
		hrc6000_air_rx_restart(AIR);
	}
}

static bool air_tx_begin(void)
{
	return active && air_on && hrc6000_air_tx_begin(AIR);
}

static bool air_tx_queue(const air_tx_chunk_t *c)
{
	return air_on && hrc6000_air_tx_queue(AIR, c);
}

static uint8_t air_tx_space(void)
{
	return air_on ? hrc6000_air_tx_space(AIR) : 0;
}

static void air_tx_end(void)
{
	if (air_on) {
		hrc6000_air_tx_end(AIR);
	}
}

static void air_tx_abort(void)
{
	if (air_on) {
		hrc6000_air_tx_abort(AIR);
	}
}

static uint32_t air_now_us(void)
{
	return now_us(NULL);
}

// Only a session that receives through the FM copy costs the MCU a modem; the chip's correlator does the others'
static bool air_rx_load(uint32_t *work_us, uint32_t *span_us)
{
	lock(NULL);	// as air_rx_counts: a session closing now is not read
	bool copy = air_on && AIR->rx_copy;
	*work_us = copy ? AIR->st.modem_us : 0;
	*span_us = copy ? AIR->st.modem_span_us : 0;
	unlock(NULL);
	return copy;
}

static bool air_rx_counts(air_rx_counts_t *c)
{
	lock(NULL);	// air_close clears air_on under the lock: a session closing now is not read
	if (!air_on) {
		unlock(NULL);
		return false;
	}
	*c = (air_rx_counts_t){ .records = AIR->st.records, .synced = AIR->st.synced, .halves = AIR->st.halves,
				.overruns = AIR->st.overruns + AIR->st.rx_overflow, .chunks = AIR->st.chunks,
				.copy_restarts = AIR->st.copy_restarts };
	unlock(NULL);
	return true;
}

const hal_air_t gd77_air = {
	.fit = air_fit, .open = air_open, .close = air_close, .rx_restart = air_rx_restart, .tx_begin = air_tx_begin,
	.tx_queue = air_tx_queue, .tx_space = air_tx_space, .tx_end = air_tx_end, .tx_abort = air_tx_abort,
	.now_us = air_now_us, .rx_load = air_rx_load, .rx_counts = air_rx_counts,
	.tx_chunk_syms = HRC6000_AIR_SYMS, .tx_queue_depth = HRC6000_AIR_TXQ,
	.tx_lead_ms = HRC6000_AIR_TX_LEAD_MS, .time_accuracy_us = HRC6000_AIR_TIME_US,
};
#endif

#endif	// CONFIG_DMR

#if CONFIG_DMR
void gd77_dmr_engine_stats(hrc6000_dmr_stats_t *out)
{
	hrc6000_dmr_stats(&eng, out);
}
#endif

void gd77_dmr_stats(gd77_dmr_stats_t *out)
{
	memset(out, 0, sizeof(*out));
#if CONFIG_DMR
	hrc6000_dmr_stats_t m;
	hrc6000_dmr_stats(&eng, &m);
	out->active = active;
	out->stack_attached = stack_cb != NULL;
	out->slot_ints = cnt.slot_ints;
	out->slot_dups = cnt.slot_dups;
	out->sys_ints = m.sys_ints;
	out->rftx_ints = m.rftx_ints;
	out->rfrx_ints = cnt.rfrx_ints;
	out->ticks = m.ticks;
	out->rx_voice = m.rx_voice;
	out->rx_data = m.rx_data + m.rx_csbk + m.rx_lc_header + m.rx_terminator;
	out->rx_crc_err = m.rx_crc_err;
	out->tx_bursts = m.tx_bursts;
	out->voice_errors = cnt.voice_errors;
	gd77_rf_dmr_counters(&out->rf_skipped, &out->rf_unarmed);
#endif
}
