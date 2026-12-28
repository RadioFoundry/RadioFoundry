// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C6000 / HR_C5000 DMR glue the Cortex-M radios share (dmr_glue.h): the slot engine on the chip's three
// interrupt lines and the deferred event task that calls the DMR stack (docs/spec/dmr-modem.md 6). The MCU accesses
// are the platform's (hrc_port.h), inline in the handlers.
//
// What runs where:
//   timeslot line (priority 5)           the board's service hook, drop the PA of the burst that ended, set up the next
//                                        slot (TX burst or receive), slot tick event
//   system line (priority 5)             copy out a received burst (status, page 2 payload or the 27-byte voice frame
//                                        over the voice port), send rejected, voice lost; clears the chip's flags
//   RF TX line (priority 5)              key the PA for our burst (the board's RF switch)
//   With a chip whose voice is read at the ticks (HR_C5000), the timeslot line runs at priority 4 and only reads the
//   voice port, ahead of a system interrupt in progress; the rest of the tick runs from a pended vector at priority 5
//   (ts_split)
//   "dmr" task (priority 5, 512 words)   drains the engine's events and calls the stack's callback; every 10 ms the
//                                        watchdog (timing stall, PA left on) and a system line left low
// Priority 5 is no more urgent than the syscall level (4), so the ISRs may notify the task. Task-level calls into the engine
// raise BASEPRI to the syscall level for the duration of their register work, which keeps the three ISRs out (they
// share the bit-banged config port).
#include <stddef.h>
#include <string.h>
#include "dmr_glue.h"

#if CONFIG_DMR	// the whole file: DMR only
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"
#include "hal_time.h"
#include "debuglink/dlog.h"
#if CONFIG_AIR
#include "modem/hrc_common/hrc6000_air.h"
#endif
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
#include "modem/hrc_common/hrc6000_bs.h"
#include "dmr/bsOutbound.h"
#endif

#define DMR_TASK_PRIORITY	(configMAX_PRIORITIES - 2)
// words: the stack's callback runs on it, 1848 bytes deep at worst (make stack-check) with the overhead and margin
#define DMR_TASK_STACK		532
#define DMR_POLL_MS		10
// The three lines (hrc_port.h)
#define INT_TS		HRC_INT_TS
#define INT_SYS		HRC_INT_SYS
#define INT_RFTX	HRC_INT_RFTX
#define MODEM_IRQ_PRIORITY	5	// the chips' three lines, one level; must stay >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY
#define TS_PORT_IRQ_PRIORITY	4	// the voice port read at the tick (ts_split): above the modem level, still under the bus mask
				// (on a part with 3 priority bits 4 and 5 are one level: the read is still the tick's first
				// access, but waits for a system interrupt already running; gotchas.md 13.11)
#define TS_BODY_IRQn		HRC_TS_BODY_IRQn	// pended by the timeslot ISR: the tick's rest
_Static_assert(HRC_TS_BODY_IRQn < HRC_SYS_IRQn, "the tick's body must come before a system interrupt pending with it");
#define R_INT_FLAGS		0x82	// the chip's system interrupt flags (modem-hrc6000.md 4.2)
#define SYS_EDGE_US		5	// a system line seen low gets this long for its handler to run before it counts as lost

static hrc6000_dmr_t eng RFOUNDRY_CPU_RAM;	// the slot ISRs' state: the CPU-only RAM (CCM, TCM), off the DMA bus
static bool ts_split;	// the timeslot line split: the voice port read at level 4, the rest at the modem level
static TaskHandle_t task;
static const hrc_glue_dmr_board_t *hooks;
static volatile bool active;
static volatile bool rf_on_rx;	// the RF is back to receive after our transmission (hrc_glue_dmr_tx_end)
static dmr_event_cb_t volatile stack_cb;
static void *volatile stack_ctx;
#if CONFIG_AIR
// An air interface session (hrc_glue_air) holds the chip: the three lines and the task go to it, and its state lives
// in the halted engine's event queue (no RAM of its own)
typedef struct {
	hrc6000_air_t a;
	hrc6000_air_buf_t b;
} __attribute__((may_alias)) air_mem_t;
_Static_assert(sizeof(air_mem_t) <= sizeof(eng.evq), "the air session no longer fits the slot engine's event queue");
#if AIR_SOFTMODEM_NXDN_RX
// ... and the soft modem, with NXDN's filter too big for what is left of the engine, in its own
static air_softmodem_t air_sm;
#define AIR_SM		(&air_sm)
#else
// ... and the soft modem of a session that receives through the FM copy lives in the engine's transmit queue and
// last-header buffer (txq through last_hdr, unused while halted; air_close clears txq_head/txq_tail, and tx_begin
// clears last_kind before last_hdr can be read; aligned for the state, or the first aligned access faults)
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
static air_event_cb_t air_cb;
static void *air_ctx;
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
	UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
	if (lock_depth++ == 0) {
		lock_mask = m;
	}
}

static void unlock(void *ctx)
{
	if (lock_depth > 0 && --lock_depth == 0) {
		portCLEAR_INTERRUPT_MASK_FROM_ISR(lock_mask);
	}
}

static void notify(void *ctx)
{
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

// A board with tx_prepare keeps the synthesizer on TX between bursts: its tx_done says when receive is back. Any other
// board's per-burst switch puts it back
static bool rf(void *ctx, bool tx)
{
	bool ok = hooks->rf_switch(tx);
	if (tx) {
		rf_on_rx = false;
	} else if (hooks->tx_prepare == NULL) {
		rf_on_rx = ok;
	}
	return ok;
}

static bool sys_line_low(void *ctx)
{
	return hrc_port_line_low(hooks->int_port, INT_SYS);
}

// For a board with tx_prepare (one synthesizer): the transmission's RF switch to TX is due (hrc_glue_dmr_tx_prepare): at
// tx_begin for own timing, at the engine's tx_slot_found for an aligned start. Before that the receiver stays on: an
// aligned start waits for the repeater's slot timing, which the HR_C5000 only gives while it receives (issue 108).
// Cleared at TX done
static volatile bool tx_rf_due;

// Timeslot ISR (the modem interrupts are in already): RF to TX two ticks ahead of the first burst, the synthesizer
// locking meanwhile
static void tx_slot_found(void *ctx)
{
	(void)ctx;
	tx_rf_due = true;
	rf_on_rx = false;
	hooks->tx_prepare();
}

// tx_slot_found only for a board with tx_prepare (hrc_glue_dmr_init): without it the engine starts an aligned
// transmission at the slot, as before
static hrc6000_dmr_ops_t ops = {
	.rf = rf, .now_us = now_us, .lock = lock, .unlock = unlock, .notify = notify, .sys_line_low = sys_line_low,
	.ctx = NULL,
};

// --- Lost interrupts (hal_dmr_modem_t.health) ---
//
// Two kinds. A transmission the engine dropped because no timeslot interrupt came for 200 ms (its tx_stalls). And a
// system request holding its line low with no edge to come: the line is edge triggered, so a flag still set after the
// handler, or one whose edge was missed, keeps it low for good and no later request interrupts. Those are serviced
// late (the timeslot ISR takes a low line, the task pends the handler) rather than dropped, but each one held a request
// back, so they are counted, once per low stretch of the line. The first loss of either kind keeps four words:
// the chip's 0x82 flags, then the platform's three (hrc_port_lost_words): the interrupt pending register, the interrupt
// port's input register (low = asserted) and the three lines' NVIC enable, pending and active bits (bits 0-2, 8-10,
// 16-18: timeslot, system, RF TX)

static volatile uint32_t sys_stuck;
static bool sys_low_counted;	// the system line's current low stretch is counted already
static uint32_t lost_seen;	// tx_stalls + sys_stuck at the last check
static uint32_t lost_ms;	// the first loss's time (never 0 once set) and words
static uint32_t lost_regs[4];

// The interrupt controller's words a lost interrupt's record keeps after the system flags (dmr.modem_lost_regs 1-3)
static void lost_words(uint32_t w[3])
{
	hrc_port_lost_words(hooks->int_port, w);
}

// From the timeslot ISR or under the lock (the modem ISRs kept out): a count rose since the last check
static void lost_check(void)
{
	uint32_t n = eng.st.tx_stalls + sys_stuck;
	if (n == lost_seen) {
		return;
	}
	lost_seen = n;
	if (lost_ms != 0) {
		return;
	}
	uint8_t flags = 0;
	(void)hrc_read(eng.dev, HRC_PAGE_SYS, R_INT_FLAGS, &flags);
	lost_regs[0] = flags;
	lost_words(&lost_regs[1]);
	lost_ms = hal_millis() | 1u;
}

#if CONFIG_AIR
// The same record for an air session's or the tap's copy, kept apart from dmr.modem_*, which count the engine's
// stalls and lost system edges (an edge lost under a session too). The air poll set the copy up again (no half for
// 200 ms): keep the first restart's words, the system flags the poll found and the three lost_words takes
static air_lost_rec_t air_lost;

static void air_lost_check(const uint32_t before[3])
{
	lock(NULL);	// against a stats reset and the view, and a close: AIR is the engine's queue again after one
	if (air_on) {
		uint32_t w[4] = { AIR->copy_lost_flags, before[0], before[1], before[2] };
		(void)air_lost_note(&air_lost, AIR->st.copy_restarts, w, hal_millis());
	}
	unlock(NULL);
}
#endif

// The handler about to run was pended by sys_line_check, not run by an edge
static volatile bool sys_pended;

// The system line is low and no edge will run its handler: count it once for this low stretch
static void sys_lost(void)
{
	if (!sys_low_counted) {
		sys_low_counted = true;
		sys_stuck++;
		lost_check();
	}
}

static void health(dmr_modem_health_t *h)
{
	lock(NULL);
	h->stalls = eng.st.tx_stalls;
	h->stuck = sys_stuck;
	h->first_ms = lost_ms;
	memcpy(h->first_regs, lost_regs, sizeof h->first_regs);
	unlock(NULL);
}

// --- Interrupts ---

#define MODEM_INT_PINS	(INT_TS | INT_SYS | INT_RFTX)

// Priorities as CMSIS numbers: the platform makes every priority bit preemptive (FreeRTOS needs it)
static void exti_setup(void)
{
	hrc_port_int_init(hooks->int_port);
	// A chip whose voice is read at the ticks: the timeslot line one level up, so the port read comes before a system
	// interrupt already running (hrc6000_dmr_isr_tick_port), still masked by every bus transfer; the rest of the tick at
	// the modem level (TS_BODY_IRQn)
	ts_split = hrc6000_dmr_reads_voice(&eng);
	NVIC_SetPriority(HRC_TS_IRQn, ts_split ? TS_PORT_IRQ_PRIORITY : MODEM_IRQ_PRIORITY);
	NVIC_SetPriority(HRC_SYS_IRQn, MODEM_IRQ_PRIORITY);
	NVIC_SetPriority(HRC_RFTX_IRQn, MODEM_IRQ_PRIORITY);
	if (ts_split) {
		NVIC_SetPriority(TS_BODY_IRQn, MODEM_IRQ_PRIORITY);
	}
}

static void exti_enable(bool on)
{
	if (on) {
		hrc_port_int_clear(MODEM_INT_PINS);
		NVIC_ClearPendingIRQ(HRC_TS_IRQn);
		NVIC_ClearPendingIRQ(HRC_SYS_IRQn);
		sys_pended = false;
		NVIC_ClearPendingIRQ(HRC_RFTX_IRQn);
		if (ts_split) {
			// Before the timeslot line: a tick right after its enable pends the body, which a clear here would lose
			NVIC_ClearPendingIRQ(TS_BODY_IRQn);
			NVIC_EnableIRQ(TS_BODY_IRQn);
		}
		NVIC_EnableIRQ(HRC_TS_IRQn);
		NVIC_EnableIRQ(HRC_SYS_IRQn);
		NVIC_EnableIRQ(HRC_RFTX_IRQn);
	} else {
		NVIC_DisableIRQ(HRC_TS_IRQn);
		NVIC_DisableIRQ(HRC_SYS_IRQn);
		NVIC_DisableIRQ(HRC_RFTX_IRQn);
		NVIC_DisableIRQ(TS_BODY_IRQn);
	}
}

static void ts_body(void);

void HRC_TS_IRQHandler(void)
{
	hrc_port_int_clear(INT_TS);
	if (!ts_split) {
		ts_body();
		return;
	}
#if CONFIG_AIR
	if (!air_on)
#endif
	{
		hrc6000_dmr_isr_tick_port(&eng);
	}
	NVIC_SetPendingIRQ(TS_BODY_IRQn);
}

// Tail-chained after the timeslot ISR at the modem level, or after the system interrupt the port read preempted.
// Numbered below the system line's vector (the platform picks one), so with both pending the tick still comes first, as
// with one line
void HRC_TS_BODY_IRQHandler(void)
{
	ts_body();
}

static void ts_body(void)
{
	// A system line low with no edge pending: its interrupt was lost (the engine services it below). With an edge
	// pending, the system ISR is simply next (both lines fell together)
	if (!sys_line_low(NULL)) {
		sys_low_counted = false;
	} else if (!hrc_port_int_pending(INT_SYS)) {
		sys_lost();
	}
	if (hooks->ts_service != NULL) {
		hooks->ts_service();
	}
#if CONFIG_AIR
	if (air_on) {
		hrc6000_air_isr_timeslot(AIR);
		return;
	}
#endif
	hrc6000_dmr_isr_timeslot(&eng);
}

void HRC_SYS_IRQHandler(void)
{
	hrc_port_int_clear(INT_SYS);
	bool late = sys_pended;
	sys_pended = false;
#if CONFIG_AIR
	if (air_on) {
		eng.st.sys_ints++;	// sys_line_check's count
		hrc6000_air_isr_sys(AIR);
		return;
	}
#endif
	if (late) {
		hrc6000_dmr_isr_sys_late(&eng);
	} else {
		hrc6000_dmr_isr_sys(&eng);
	}
}

void HRC_RFTX_IRQHandler(void)
{
	hrc_port_int_clear(INT_RFTX);
#if CONFIG_AIR
	if (air_on) {
		hrc6000_air_isr_rftx(AIR);
		return;
	}
#endif
	hrc6000_dmr_isr_rftx(&eng);
}

// --- RX trace (debug link log) ---
//
// What the engine delivered, one entry per burst event, in the call stack's trace format (core/dmr/call/dmr_call.c)
// so the two can be diffed:  drx @<slot> <burst><ts><cc>~<ms>[/<slots since the previous entry>] ...
// burst: as the stack's (A-F voice, P H T K M N U R S W I X data by type, L voice lost), lower case when the report
// was not in step (outside 1-12 ms after the timeslot interrupt); cc: the burst's color code (hex); ms: when the
// report came after its timeslot interrupt (? = unknown: serviced at the next timeslot interrupt)

#if CONFIG_DEBUGLINK
#define TRACE_PER_LINE	6
#define TRACE_IDLE_TICKS	10	// flush a part line after this many slots without a burst

static struct {
	bool off;
	char line[88];
	uint8_t len, n;
	uint32_t last_slot;
} tr;

static void tr_put(char c)
{
	if (tr.len < sizeof(tr.line) - 1) {
		tr.line[tr.len++] = c;
	}
}

static void tr_put_u(uint32_t v)
{
	char t[10];
	int n = 0;
	do {
		t[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v && n < 10);
	while (n) {
		tr_put(t[--n]);
	}
}

static void tr_flush(void)
{
	if (tr.n) {
		tr.line[tr.len] = '\0';
		dlog("%s", tr.line);
	}
	tr.n = 0;
	tr.len = 0;
}

static void trace_event(const dmr_event_t *ev)
{
	if (tr.off) {
		return;
	}
	if (ev->kind == DMR_EV_SLOT_TICK) {
		if (tr.n && (uint32_t)(ev->arg - tr.last_slot) > TRACE_IDLE_TICKS) {
			tr_flush();
		}
		return;
	}
	static const char data[11] = { 'P', 'H', 'T', 'K', 'M', 'N', 'U', 'R', 'S', 'I', 'W' };
	char burst;
	uint8_t cc = 0;
	uint8_t ms = 255;
	if (ev->kind == DMR_EV_BURST_RX && ev->burst != NULL) {
		const dmr_burst_t *b = ev->burst;
		if (b->kind == DMR_BURST_VOICE) {
			burst = (char)('A' + b->voice_index % 6u);
		} else {
			burst = b->kind < sizeof(data) ? data[b->kind] : 'X';
		}
		if (!b->in_step) {
			burst = (char)(burst - 'A' + 'a');
		}
		cc = b->cc & 0x0Fu;
		ms = hrc6000_dmr_pop_ms(&eng);
	} else if (ev->kind == DMR_EV_VOICE_LOST) {
		burst = 'L';
	} else {
		return;
	}
	if (tr.n == 0) {
		tr.len = 0;
		tr_put('d');
		tr_put('r');
		tr_put('x');
		tr_put(' ');
		tr_put('@');
		tr_put_u(ev->arg);
	}
	tr_put(' ');
	tr_put(burst);
	tr_put((char)('0' + (ev->ts >= 0 && ev->ts <= 2 ? ev->ts : 9)));
	tr_put("0123456789ABCDEF"[cc]);
	if (burst != 'L') {
		tr_put('~');
		if (ms == 255) {
			tr_put('?');
		} else {
			tr_put_u(ms);
		}
	}
	if (tr.n) {
		tr_put('/');
		tr_put_u(ev->arg - tr.last_slot);
	}
	tr.last_slot = ev->arg;
	if (++tr.n >= TRACE_PER_LINE) {
		tr_flush();
	}
}

// The sticky LC trace (hrc6000_dmr.h, hrc6000_lc_trace_t): one line per capture and one per look at page 2 until the
// reception's LC was handed over:
//   dle cap<how> <src>                             how: 0 status report, A lone burst A, T burst taken
//   dle <ev><res> @<ticks since the capture> v<voice bursts taken> <page 2's source ID>
static struct {
	uint16_t seq, serial;
	uint8_t n;
} lt;

static void trace_lc(void)
{
	if (tr.off) {
		return;
	}
	hrc6000_lc_trace_t t[HRC6000_LC_TRACE_N];
	lock(NULL);
	uint16_t serial = eng.st.lc_serial, seq = eng.st.lc_cap_seq;
	uint8_t n = eng.st.lc_n;
	char how = eng.st.lc_cap_how;
	uint32_t cap = eng.st.lc_cap_src;
	memcpy(t, eng.st.lc_tr, sizeof(t));
	unlock(NULL);
	if (serial == lt.serial) {
		return;
	}
	lt.serial = serial;
	if (seq != lt.seq) {
		lt.seq = seq;
		lt.n = 0;
		tr_flush();
		dlog("dle cap%c %u", how != 0 ? how : '?', (unsigned)cap);
	}
	for (; lt.n < n && lt.n < HRC6000_LC_TRACE_N; lt.n++) {
		const hrc6000_lc_trace_t *x = &t[lt.n];
		dlog("dle %c%c @%u v%u %u", x->ev, x->res, x->tk, x->vss, (unsigned)x->src);
	}
}
#endif

void hrc_glue_dmr_set_trace(bool on)
{
#if CONFIG_DEBUGLINK
	tr.off = !on;
	if (!on) {
		tr.n = 0;
	}
#else
	(void)on;
#endif
}

// --- Deferred event task ---

// A flag still holds the system line low: no edge will come, so the handler is pended. Nothing masks the modem
// interrupts here, so a line that fell just now has its handler run within the short wait; still low after it, with no
// handler run, the edge was lost
static void sys_line_check(void)
{
	if (!sys_line_low(NULL)) {
		if (sys_low_counted) {
			lock(NULL);	// the timeslot ISR sets it: not cleared under a line that fell meanwhile
			sys_low_counted = sys_line_low(NULL);
			unlock(NULL);
		}
		return;
	}
	uint32_t ints = eng.st.sys_ints;
	hal_delay_us(SYS_EDGE_US);
	if (!sys_line_low(NULL) || eng.st.sys_ints != ints) {
		return;
	}
	lock(NULL);
	sys_lost();
	unlock(NULL);
	sys_pended = true;
	NVIC_SetPendingIRQ(HRC_SYS_IRQn);
}

#if CONFIG_DMR
// The soft combiner (dmr-modem.md 2.2.1), about 2 KB of heap, held only while DMR runs: set and freed by this task,
// the one that combines
_Static_assert(sizeof(dmrSoftComb_t) <= RTOS_HEAP_DMR_SOFT, "the heap is sized for one combiner (app/rtos_heap.h)");
static const dmrSoftHoldOps_t soft_ops = { pvPortMalloc, vPortFree, lock, unlock };
static dmrSoftHold_t soft_hold = { &eng.soft, &soft_ops, { 0 } };
#endif

static void dmr_task(void *arg)
{
	(void)arg;
	dmr_event_t ev;
	dmr_burst_t burst;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DMR_POLL_MS));
#if CONFIG_DMR
		dmrSoftHoldSet(&soft_hold, active && !AIR_ON());
#endif
		if (active) {
			hrc6000_dmr_poll(&eng);
			if (eng.st.tx_stalls + sys_stuck != lost_seen) {
				lock(NULL);
				lost_check();
				unlock(NULL);
			}
			sys_line_check();
		}
#if CONFIG_AIR
		if (air_on) {
			uint32_t w[3];
			lost_words(w);
			hrc6000_air_poll(AIR);	// the engine is halted: nothing of its own to pop
			if (AIR->st.copy_restarts != air_lost.seen) {
				air_lost_check(w);
			}
			continue;
		}
#endif
		while (hrc6000_dmr_pop(&eng, &ev, &burst)) {
#if CONFIG_DEBUGLINK
			trace_lc();	// before the burst: an LC looked at when its report was taken
			trace_event(&ev);
#endif
			if (ev.kind == DMR_EV_TX_DONE && hooks->tx_prepare != NULL) {
				lock(NULL);
				tx_rf_due = false;
				rf_on_rx = hooks->tx_done != NULL && hooks->tx_done();
				unlock(NULL);
			}
			dmr_event_cb_t cb = stack_cb;
			if (cb != NULL) {
				cb(&ev, stack_ctx);
			}
		}
	}
}

// --- The board's radio code ---

static bool carrier(void *ctx)
{
	(void)ctx;
	return hooks->carrier();
}

void hrc_glue_dmr_init(hrc_t *modem, const hrc_glue_dmr_board_t *b)
{
	hooks = b;
	ops.tx_slot_found = b->tx_prepare != NULL ? tx_slot_found : NULL;
	ops.carrier = b->carrier != NULL ? carrier : NULL;
	hrc6000_dmr_init(&eng, modem, &ops);
	exti_setup();
	exti_enable(false);
	if (task == NULL) {
		RTOS_TASK(dmr_task, "dmr", DMR_TASK_STACK, NULL, DMR_TASK_PRIORITY, &task);
	}
}

void hrc_glue_dmr_enter(void)
{
	rf_on_rx = false;
#if CONFIG_AIR
	if (air_on) {
		// Back in DMR under a session (the board wrote the chip's DMR set-up): its receive set-up again
		active = true;
		exti_enable(true);
		hrc6000_air_rx_restart(AIR);
		if (sys_line_low(NULL)) {
			NVIC_SetPendingIRQ(HRC_SYS_IRQn);
		}
		return;
	}
#endif
	hrc6000_dmr_run(&eng);
	active = true;
	exti_enable(true);
	if (sys_line_low(NULL)) {
		NVIC_SetPendingIRQ(HRC_SYS_IRQn);	// a flag from before (FM) holds the line low: no edge will come, nor is one lost
	}
}

void hrc_glue_dmr_leave(void)
{
	exti_enable(false);
	active = false;
#if CONFIG_AIR
	if (air_on) {
		hrc6000_air_suspend(AIR);	// a transmission ends (TX_DONE); the engine is halted already
		rf_on_rx = false;
		return;
	}
#endif
	hrc6000_dmr_halt(&eng);
	rf_on_rx = false;	// after the halt: its switch back to RX doesn't count outside DMR
}

bool hrc_glue_dmr_tx_end(void)
{
	if (!rf_on_rx || hooks == NULL || hooks->tx_end == NULL) {
		return false;
	}
	rf_on_rx = false;	// once: a later rx() is a full set-up
	hooks->tx_end();
	return true;
}

void hrc_glue_dmr_rx_restart(void)
{
	rf_on_rx = false;
#if CONFIG_AIR
	if (air_on) {
		hrc6000_air_rx_restart(AIR);
		return;
	}
#endif
	hrc6000_dmr_rx_restart(&eng);
}

void hrc_glue_dmr_tx_prepare(void)
{
	if (hooks == NULL || hooks->tx_prepare == NULL || !tx_rf_due) {
		return;
	}
	lock(NULL);
	rf_on_rx = false;
	hooks->tx_prepare();
	unlock(NULL);
	if (hooks->tx_wait_lock != NULL) {
		hooks->tx_wait_lock();
	}
}

bool hrc_glue_dmr_tx_active(void)
{
#if CONFIG_AIR
	if (air_on) {
		return active && hrc6000_air_tx_active(AIR);
	}
#endif
	return active && hrc6000_dmr_is_transmitting(&eng);
}

bool hrc_glue_dmr_tx_listening(void)
{
	return active && !AIR_ON() && eng.tx_listen;
}

bool hrc_glue_dmr_tx_continuous(void)
{
	return active && AIR_ON();
}

bool hrc_glue_dmr_tx_last_out(void)
{
#if CONFIG_AIR
	if (air_on) {
		return active && hrc6000_air_tx_last_out(AIR);
	}
#endif
	return active && hrc6000_dmr_tx_last_out(&eng);
}

bool hrc_glue_dmr_bs_boundary_us(uint32_t *us)
{
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (!active || !hrc6000_bs_active(&eng) || !eng.timing) {
		return false;
	}
	*us = 30000u - ((now_us(NULL) - eng.t_tick) % 30000u);
	return true;
#else
	(void)us;
	return false;
#endif
}

void hrc_glue_dmr_tx_drop(void)
{
	if (!active) {
		return;
	}
#if CONFIG_AIR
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
	if (!active) {
		return false;	// the radio is not in DMR mode (set_mode(RADIO_MODE_DMR) first)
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
		hrc_glue_dmr_tx_drop();
	}
}

static void configure(const dmr_config_t *cfg)
{
	hrc6000_dmr_configure(&eng, cfg);
}

static void rx_restart(void)
{
	hrc6000_dmr_rx_restart(&eng);
}

static void rx_lock_slot(int8_t ts)
{
	hrc6000_dmr_rx_lock_slot(&eng, ts);
}

static void rx_call_ended(void)
{
	hrc6000_dmr_rx_call_ended(&eng);
}

static bool tx_begin(dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	if (!active) {
		return false;
	}
	tx_rf_due = timing != DMR_TIMING_ALIGNED;
	hrc_glue_dmr_tx_prepare();
	return hrc6000_dmr_tx_begin(&eng, timing, ts, access);
}

static void tx_listen(void)
{
	hrc6000_dmr_tx_listen(&eng);
}

static bool tx_listen_split(void)
{
	if (hooks == NULL || !hooks->listen_split) {
		return false;
	}
	tx_listen();
	return true;
}

static int8_t tx_fill(const dmr_tx_burst_t *b)
{
	return hrc6000_dmr_tx_fill(&eng, b);
}

static bool tx_queue(const dmr_tx_burst_t *b)
{
	return hrc6000_dmr_tx_queue(&eng, b);
}

static uint8_t tx_queue_space(void)
{
	return hrc6000_dmr_tx_queue_space(&eng);
}

static void tx_end(void)
{
	hrc6000_dmr_tx_end(&eng);
}

static void tx_abort(void)
{
	hrc6000_dmr_tx_abort(&eng);
}
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
static bool ms_begin(dmr_access_t access)
{
	if (!active) {
		return false;
	}
	tx_rf_due = false;
	hrc_glue_dmr_tx_prepare();
	return hrc6000_dmr_ms_begin(&eng, access);
}

static bool ms_queue(int8_t ts, const dmr_tx_burst_t *b, const uint8_t lc[9])
{
	return hrc6000_dmr_ms_queue(&eng, ts, b, lc);
}

static uint8_t ms_space(int8_t ts)
{
	return hrc6000_dmr_ms_space(&eng, ts);
}

static void ms_end(void)
{
	hrc6000_dmr_ms_end(&eng);
}

static void ms_abort(void)
{
	hrc6000_dmr_ms_abort(&eng);
}

static bool ms_keyed(void)
{
	return hrc6000_dmr_ms_keyed(&eng);
}

#define MS_OPS	.ms_begin = ms_begin, .ms_queue = ms_queue, .ms_space = ms_space, .ms_end = ms_end, \
		.ms_abort = ms_abort, .ms_keyed = ms_keyed,
#else
#define MS_OPS
#endif


static void set_embedded_lc(const uint8_t lc[9])
{
	hrc6000_dmr_set_embedded_lc(&eng, lc);
}

static void set_cc_filter(int8_t cc)
{
	hrc6000_dmr_set_cc_filter(&eng, cc);
}

static bool is_transmitting(void)
{
	return hrc6000_dmr_is_transmitting(&eng);
}

#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
// --- Split duplex (docs/spec/split-duplex.md 5): the slot clock and the TX half's BS outbound (hrc6000_bs.c) ---

static hrc6000_bs_t bs;

static uint32_t split_now_us(void)
{
	return now_us(NULL);
}

static bool slot_clock(uint32_t *counter, uint32_t *t_us, int8_t *ts)
{
	return active && hrc6000_bs_slot_clock(&eng, counter, t_us, ts);
}

static bool bs_start(const dmr_bs_config_t *cfg)
{
	return active && hrc6000_bs_start(&bs, &eng, cfg, bsOutboundRawSlot);
}

static void bs_key(bool on)
{
	hrc6000_bs_key(&eng, on);
}

static bool bs_queue(int8_t ts, const dmr_tx_burst_t *b, const dmr_cach_t *cach, const uint8_t *emb_lc)
{
	return hrc6000_bs_queue(&eng, ts, b, cach, emb_lc);
}

static bool bs_queue_at(uint32_t counter, int8_t ts, const dmr_tx_burst_t *b, const dmr_cach_t *cach,
			const uint8_t *emb_lc)
{
	return hrc6000_bs_queue_at(&eng, counter, ts, b, cach, emb_lc);
}

static bool bs_restart(uint32_t t_us, int8_t ts)
{
	return active && hrc6000_bs_restart(&eng, t_us, ts);
}

static uint8_t bs_space(int8_t ts)
{
	return hrc6000_bs_space(&eng, ts);
}

static bool bs_pending(void) { return hrc6000_bs_pending(&eng); }

static void bs_stop(void)
{
	if (hrc6000_bs_active(&eng)) {
		hrc6000_bs_stop(&eng);
	}
}

static bool bs_keyed(void)
{
	return hrc6000_bs_keyed(&eng);
}
#define SPLIT_OPS	.now_us = split_now_us, .slot_clock = slot_clock, .bs_start = bs_start, .bs_key = bs_key, \
			.bs_queue = bs_queue, .bs_space = bs_space, .bs_pending = bs_pending, .bs_stop = bs_stop, \
			.bs_keyed = bs_keyed, \
			.bs_cach = HRC6000_BS_CACH_METHOD, .bs_queue_at = bs_queue_at, .bs_restart = bs_restart, \
			.bs_air_delay_us = HRC6000_BS_AIR_DELAY_US,
#else
#define SPLIT_OPS
#endif

const hal_dmr_modem_t hrc_glue_dmr = {
	.start = start, .stop = stop, .configure = configure, .rx_restart = rx_restart, .rx_lock_slot = rx_lock_slot,
	.rx_call_ended = rx_call_ended,
	.tx_begin = tx_begin, .tx_queue = tx_queue, .tx_queue_space = tx_queue_space, .tx_end = tx_end,
	.tx_abort = tx_abort, .set_embedded_lc = set_embedded_lc,
	.set_cc_filter = set_cc_filter, .is_transmitting = is_transmitting, .tx_listen = tx_listen,
	.tx_listen_split = tx_listen_split, .tx_fill = tx_fill, .health = health,
	.rx_one_copy = true,
	MS_OPS
	SPLIT_OPS
};

#if CONFIG_AIR
// --- hal_air_t: the physical layer pipe (hrc6000_air.c) ---

// A one-synthesizer board (tx_prepare) puts its receiver back at the end of a transmission, as after a DMR one
static void air_tx_done(void)
{
	if (hooks->tx_prepare != NULL) {
		lock(NULL);
		tx_rf_due = false;
		rf_on_rx = hooks->tx_done != NULL && hooks->tx_done();
		unlock(NULL);
	}
}

static void air_event(const air_event_t *ev, void *ctx)
{
	(void)ctx;
	if (ev->kind == AIR_EV_TX_DONE) {
		air_tx_done();
	}
	air_event_cb_t cb = air_cb;
	if (cb != NULL) {
		cb(ev, air_ctx);
	}
}

// The FM copy as this board gives it (its band and rx_eq), NULL when its RF chip doesn't feed the flat discriminator
static const hal_baseband_t *air_tap(void)
{
	return hooks != NULL ? hooks->air_tap : NULL;
}

static bool air_copy_only(void)
{
	return air_tap() != NULL && hooks->air_rx_copy;
}

// The chip's description (the HR_C5000 has no physical layer receive), NULL before hrc_glue_dmr_init
static const hrc_chip_t *air_chip(void)
{
	return eng.dev != NULL ? hrc_chip(eng.dev) : NULL;
}

static uint32_t air_fit(const air_profile_t *p)
{
	uint32_t f = hrc6000_air_fit_tap(p, air_chip(), air_tap(), air_copy_only());
	if (f != 0 && (hooks == NULL || !hooks->air_verified)) {
		f |= AIR_FIT_UNTESTED;
	}
	return f;
}

// The chip from the halted engine to a session or the tap: the engine's queues become their memory (locked after)
static void air_take(void)
{
	hrc6000_dmr_halt(&eng);
	lock(NULL);
	eng.evq_tail = eng.evq_head;	// what the engine left is dropped: its queue is the session's memory now
	eng.txq_tail = eng.txq_head;
	air_lost.seen = 0;	// the session's stats start at 0
	hrc6000_air_init(AIR, eng.dev, &ops, &((air_mem_t *)(void *)eng.evq)->b, AIR_SM,
			 air_tap(), air_copy_only());
}

// Rule 1 (hal_air.h): in DMR the speaker carries only the codec's PCM, and in the FM copy set-up the chip's FM
// receive doesn't reach the line out; the session keeps the FM feed-through off. Rule 2: in the physical layer mode
// the modulator sends TX RAM only
static bool air_open(const air_profile_t *p, air_event_cb_t cb, void *ctx)
{
	if (hooks == NULL || !active || air_on || hrc6000_dmr_is_transmitting(&eng)
	    || hrc6000_air_fit_tap(p, air_chip(), air_tap(), air_copy_only()) == 0) {
		return false;
	}
	air_cb = cb;
	air_ctx = ctx;
	air_take();
	bool ok = hrc6000_air_open(AIR, p, air_event, NULL);
	air_on = ok;
	unlock(NULL);
	if (!ok) {
		eng.txq_head = eng.txq_tail = 0;
		hrc6000_dmr_run(&eng);
		return false;
	}
	if (sys_line_low(NULL)) {
		NVIC_SetPendingIRQ(HRC_SYS_IRQn);	// a flag the halted engine left holds the line low
	}
	return true;
}

static void air_close(void)
{
	if (!air_on) {
		return;
	}
	bool was_tx = hrc6000_air_tx_active(AIR);
	lock(NULL);
	hrc6000_air_close(AIR, active);
	air_on = false;
	eng.txq_head = eng.txq_tail = 0;	// the soft modem's memory is the engine's queue again
	unlock(NULL);
	hrc6000_air_own_stop(AIR);
	air_cb = NULL;
	if (was_tx) {
		air_tx_done();
	}
	if (active) {
		hrc6000_dmr_run(&eng);
		if (sys_line_low(NULL)) {
			NVIC_SetPendingIRQ(HRC_SYS_IRQn);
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
	if (!active || !air_on) {
		return false;
	}
	tx_rf_due = true;
	hrc_glue_dmr_tx_prepare();	// a one-synthesizer board's transmitter on the carrier, locked
	if (!hrc6000_air_tx_begin(AIR)) {
		air_tx_done();
		return false;
	}
	return true;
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

uint32_t hrc_glue_air_now_us(void)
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
				.copy_restarts = AIR->st.copy_restarts, .lost_ms = air_lost.ms };
	memcpy(c->lost_regs, air_lost.regs, sizeof c->lost_regs);
	unlock(NULL);
	return true;
}

const hal_air_t hrc_glue_air = {
	.fit = air_fit, .open = air_open, .close = air_close, .rx_restart = air_rx_restart, .tx_begin = air_tx_begin,
	.tx_queue = air_tx_queue, .tx_space = air_tx_space, .tx_end = air_tx_end, .tx_abort = air_tx_abort,
	.now_us = hrc_glue_air_now_us, .slot_clock = NULL, .slot_slew = NULL, .rx_load = air_rx_load, .rx_counts = air_rx_counts,
	.tx_chunk_syms = HRC6000_AIR_SYMS,
	.tx_queue_depth = HRC6000_AIR_TXQ, .tx_lead_ms = HRC6000_AIR_TX_LEAD_MS, .time_accuracy_us = HRC6000_AIR_TIME_US,
};

// --- hal_baseband_t: the FM copy as the board's receive tap (hrc6000_air.c) ---

bool hrc_glue_tap_start(void)
{
	if (air_tap() == NULL || !active || air_on || hrc6000_dmr_is_transmitting(&eng)) {
		return false;	// no copy on this board, not in DMR, or a session or a DMR transmission holds the chip
	}
	air_take();
	bool ok = hrc6000_air_tap_start(AIR);
	air_on = ok;
	unlock(NULL);
	if (!ok) {
		eng.txq_head = eng.txq_tail = 0;
		hrc6000_dmr_run(&eng);
		return false;
	}
	if (sys_line_low(NULL)) {
		NVIC_SetPendingIRQ(HRC_SYS_IRQn);
	}
	return true;
}

uint16_t hrc_glue_tap_read(int16_t *buf, uint16_t max)
{
	return air_on ? hrc6000_air_tap_read(AIR, buf, max) : 0;
}

void hrc_glue_tap_stop(void)
{
	if (!air_on || !AIR->tap) {
		return;
	}
	lock(NULL);
	hrc6000_air_tap_stop(AIR, active);
	air_on = false;
	eng.txq_head = eng.txq_tail = 0;
	unlock(NULL);
	if (active) {
		hrc6000_dmr_run(&eng);
		if (sys_line_low(NULL)) {
			NVIC_SetPendingIRQ(HRC_SYS_IRQn);
		}
	}
}

uint32_t hrc_glue_tap_time(void)
{
	return air_on ? hrc6000_air_tap_time(AIR) : now_us(NULL);
}


hrc_t *hrc_glue_copy_chip(void)
{
	return air_on && AIR->copy ? eng.dev : NULL;
}
#endif

// --- Bring-up counters ---

// The RF switch counters live in the board's radio code: a reset keeps their values here and reports the difference
static uint32_t rf_base[3];

static void rf_counters(uint32_t *skipped, uint32_t *unarmed, uint32_t *rx)
{
	*skipped = *unarmed = *rx = 0;
	if (hooks != NULL && hooks->rf_counters != NULL) {
		hooks->rf_counters(skipped, unarmed, rx);
	}
}

void hrc_glue_dmr_stats(hrc_glue_dmr_stats_t *out)
{
	out->active = active;
	out->stack_attached = stack_cb != NULL;
	hrc6000_dmr_stats(&eng, &out->modem);
	rf_counters(&out->rf_skipped, &out->rf_unarmed, &out->rf_rx);
	out->rf_skipped -= rf_base[0];
	out->rf_unarmed -= rf_base[1];
	out->rf_rx -= rf_base[2];
}

void hrc_glue_dmr_stats_reset(void)
{
	// Every field before last_r5f is a uint32_t counter (hrc6000_dmr.h); the ISRs update them, so under the lock
	lock(NULL);
	memset(&eng.st, 0, offsetof(hrc6000_dmr_stats_t, last_r5f));
	sys_stuck = 0;
	lost_seen = 0;	// the loss record goes with its counters: health() would show a first loss from before the reset
	lost_ms = 0;
	memset(lost_regs, 0, sizeof lost_regs);
#if CONFIG_AIR
	air_lost.ms = 0;
	memset(air_lost.regs, 0, sizeof air_lost.regs);
#endif
	unlock(NULL);
	rf_counters(&rf_base[0], &rf_base[1], &rf_base[2]);
}

typedef struct {
	char *p, *end;
} out_t;

static void put(out_t *o, const char *s)
{
	while (*s && o->p < o->end) {
		*o->p++ = *s++;
	}
}

static void put_c(out_t *o, char c)
{
	if (o->p < o->end) {
		*o->p++ = c;
	}
}

static void put_u(out_t *o, uint32_t v)
{
	char t[11];
	int n = 0;
	do {
		t[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v && n < 10);
	while (n && o->p < o->end) {
		*o->p++ = t[--n];
	}
}

static void put_x2(out_t *o, uint8_t v)
{
	if (o->p + 2 <= o->end) {
		*o->p++ = "0123456789ABCDEF"[v >> 4];
		*o->p++ = "0123456789ABCDEF"[v & 15u];
	}
}

static void put_kv(out_t *o, const char *k, uint32_t v)
{
	put(o, k);
	put_u(o, v);
}

static void put_four(out_t *o, const char *label, const uint32_t *v)
{
	put(o, label);
	for (int k = 0; k < 4; k++) {
		put(o, " ");
		put_u(o, v[k]);
	}
}

// Lines of at most about 26 characters (the diagnostics page)
bool hrc_glue_dmr_stats_line(uint8_t i, char *buf, uint8_t len)
{
	static const char *const sync_names[] = { "MS", "BS", "T1", "T2", "--" };
	if (len == 0) {
		return false;
	}
	hrc_glue_dmr_stats_t s;
	hrc_glue_dmr_stats(&s);
	const hrc6000_dmr_stats_t *m = &s.modem;
	out_t o = { buf, buf + len - 1 };
	switch (i) {
	case 0:		// alive: slot ticks climb by 33 per second once a DMR signal gave the chip timing
		put(&o, s.active ? "DMR on" : "DMR off");
		put(&o, s.stack_attached ? "+cb" : "");
		put_kv(&o, " tk", m->ticks);
		put_kv(&o, " si", m->sys_ints);
		break;
	case 1:		// bursts delivered
		put_kv(&o, "V", m->rx_voice);
		put_kv(&o, " H", m->rx_lc_header);
		put_kv(&o, " T", m->rx_terminator);
		put_kv(&o, " I", m->rx_idle);
		break;
	case 2:
		put_kv(&o, "C", m->rx_csbk);
		put_kv(&o, " D", m->rx_data);
		put_kv(&o, " crc", m->rx_crc_err);
		put_kv(&o, " rc", m->rx_rc);
		put_kv(&o, " rcr", m->rc_reports);	// reverse channel: from the chip's reports, from the raw bursts
		put_kv(&o, " rct", m->rc_tap);
		put_kv(&o, "/", m->rc_tap_changed);
		break;
	case 3:		// last burst: CC, sync family as decoded, slot, delay; raw 0x5F
		put_kv(&o, "cc", m->last_cc);
		put(&o, " ");
		put(&o, sync_names[m->last_sync >= DMR_SYNC_MS && m->last_sync <= DMR_SYNC_TS2 ? m->last_sync - 1 : 4]);
		put_kv(&o, " ts", (uint32_t)(m->last_ts < 0 ? 0 : m->last_ts));
		put_kv(&o, " @", m->last_report_ms);
		put(&o, " 5F=");
		put_x2(&o, m->last_r5f);
		break;
	case 4:		// raw 0x51 of the last report and of the last non-voice one; 0x42 at the last tick
		put(&o, "51=");
		put_x2(&o, m->last_r51);
		put(&o, " d51=");
		put_x2(&o, m->last_data_r51);
		put(&o, " 42=");
		put_x2(&o, m->last_r42);
		break;
	case 5:		// every report by 0x51 sync class (bits 1-0), before filtering
		put_four(&o, "cls", m->by_class);
		break;
	case 6:		// ... by 0x51 type (bits 7-4): data types 0-8, voice 9-E
	case 7:
	case 8:
	case 9: {
		static const char *const labels[] = { "t0-3", "t4-7", "t8-B", "tC-F" };
		put_four(&o, labels[i - 6], &m->by_type[(i - 6) * 4]);
		break;
	}
	case 10:	// ... by 0x5F bits 1-0 (an HR_C5000 has no 0x5F: all in column 0)
		put_four(&o, "5F", m->by_r5f);
		break;
	case 11:	// ... by delay after the tick: <1 <3 <6 ms (then line 12: <12 <22 >=22); post-access interrupts
		put_kv(&o, "ms ", m->dt_hist[0]);
		put_kv(&o, " ", m->dt_hist[1]);
		put_kv(&o, " ", m->dt_hist[2]);
		put_kv(&o, " le", m->late_entry);
		break;
	case 12:
		put_kv(&o, "ms12 ", m->dt_hist[3]);
		put_kv(&o, " 22 ", m->dt_hist[4]);
		put_kv(&o, " >", m->dt_hist[5]);
		put_kv(&o, " oos", m->rx_out_of_step);
		break;
	case 13:	// dropped duplicates: same tick, off timing, repeat
		put_kv(&o, "dup s", m->rx_dup_slot);
		put_kv(&o, " x", m->rx_dup_extra);
		put_kv(&o, " e", m->rx_echo);
		put_kv(&o, " r", m->rx_dup_repeat);
		put_kv(&o, " ov", m->ev_overflow);
		put_kv(&o, " st", m->stalls);
		break;
	case 14:	// restarts by reason: idle, lost, out of step, cc, command, stall + tx end, aligned start deaf; holds after a
		// transmission
		put_kv(&o, "rs i", m->rs_why[HRC6000_RS_IDLE]);
		put_kv(&o, " l", m->rs_why[HRC6000_RS_LOST]);
		put_kv(&o, " o", m->rs_why[HRC6000_RS_OOS]);
		put_kv(&o, " c", m->rs_why[HRC6000_RS_CC]);
		put_kv(&o, " m", m->rs_why[HRC6000_RS_CMD]);
		put_kv(&o, " s", m->rs_why[HRC6000_RS_STALL] + m->rs_why[HRC6000_RS_TX_END]);
		put_kv(&o, " a", m->rs_why[HRC6000_RS_ALIGN]);
		put_kv(&o, " h", m->rx_holds);
		break;
	case 16:	// class 0 reports: no superframe on their slot, stale number, taken by sequence, number skipped,
			// renumbered by the frame count
		put_kv(&o, "v0 nc", m->rx_no_call);
		put_kv(&o, " st", m->rx_stale);
		put_kv(&o, " sf", m->rx_seq_fill);
		put_kv(&o, " sj", m->rx_seq_jump);
		put_kv(&o, " sx", m->rx_seq_fix);
		break;
	case 17:	// lone voice syncs dropped (no B after); voice CCs replaced (filter / superframe); system interrupts
			// serviced at the timeslot interrupt (line still low, no edge); restarts for no sync behind the reports
		put_kv(&o, "v1 lone", m->rx_lone);
		put_kv(&o, " acc", m->rx_a_cc);
		put_kv(&o, " at", m->sys_at_tick);
		put_kv(&o, " d", m->rs_why[HRC6000_RS_DEAF]);
		break;
	case 18:	// the sticky LC rule at burst F (no LC yet): new (taken), same as the capture (held back), same
			// but taken by the voice count, CRC error
		put_kv(&o, "lc n=", m->lc_f_new);
		put_kv(&o, " s=", m->lc_f_stale);
		put_kv(&o, " v=", m->lc_f_count);
		put_kv(&o, " c=", m->lc_f_crc);
		break;
	case 19:	// ... a new LC found at the next A, at F's repeated report, at a post-access interrupt; kept ones
			// handed over with the next voice burst; LCs held back as the other slot's call's
		put_kv(&o, "lc2 a=", m->lc_a_new);
		put_kv(&o, " f=", m->lc_rep_new);
		put_kv(&o, " p=", m->lc_pa_new);
		put_kv(&o, " k=", m->lc_kept);
		put_kv(&o, " o=", m->lc_other_slot);
		put_kv(&o, " r=", m->lc_resumed);
		break;
	case 20: {	// the last reception's LC trace: capture (how, source ID), then <ev><res><ticks> per look
		put(&o, "lt ");
		put_c(&o, m->lc_cap_how != 0 ? m->lc_cap_how : '?');
		put_u(&o, m->lc_cap_src);
		for (uint8_t k = 0; k < m->lc_n && k < HRC6000_LC_TRACE_N; k++) {
			put_c(&o, ' ');
			put_c(&o, m->lc_tr[k].ev);
			put_c(&o, m->lc_tr[k].res);
			put_u(&o, m->lc_tr[k].tk);
		}
		break;
	}
	case 22:	// tick reads: receptions, bursts; reads lost, the port unchanged / changed but no frame checked (a dropout)
		put_kv(&o, "tr c", m->tr_calls);
		put_kv(&o, " b", m->tr_bursts);
		put_kv(&o, " same", m->tr_miss_same);
		put_kv(&o, " bad", m->tr_miss_bad);
		break;
	case 24:	// embedded LCs put together from the tap, voice indexes the EMB corrected; voice bursts with a CRC
			// error, the last one's voice index and its place in the LC look
		put_kv(&o, "emb", m->tr_emb_lcs);
		put_kv(&o, " bd", m->tr_emb_bd);
		put_kv(&o, " fix", m->tr_index_fix);
		put_kv(&o, " cv", m->rx_crc_voice);
		put_kv(&o, " i", m->crc_voice_idx);
		put_kv(&o, " n", m->crc_voice_n);
		break;
	case 21:	// the split duplex TX half's BS outbound (split-duplex.md 11.6)
#if CONFIG_HOTSPOT_SPLIT
		put_kv(&o, "bs sl", bs.st.slots);
		put_kv(&o, " b", bs.st.bursts);
		put_kv(&o, " u", bs.st.underruns);
		put_kv(&o, " k", bs.st.keyups);
		put_kv(&o, " c", bs.st.cach_written);
		put_kv(&o, " rf", bs.st.rf_fail);
		put_kv(&o, " st", bs.st.stalls);
		put_kv(&o, " rs", bs.st.restarts);
		put_kv(&o, " ri", bs.st.rs_ignored);
		put_kv(&o, " r1", (uint32_t)bs.st.rs_dt[0]);
		put_kv(&o, " r2", (uint32_t)bs.st.rs_dt[1]);
		put_kv(&o, " r3", (uint32_t)bs.st.rs_dt[2]);
#else
		put(&o, "bs -");
#endif
		break;
	case 23: {	// soft combining (dmr-modem.md 2.2.1): bursts taken, sets decoded, payloads replaced, stages
			// overwritten before they were taken
#if CONFIG_DMR
		dmrSoftStats_t ss;
		dmrSoftHoldStats(&soft_hold, &ss);
		put_kv(&o, "soft t", ss.taken);
		put_kv(&o, " c", ss.combined);
		put_kv(&o, " x", ss.changed);
		put_kv(&o, " s", ss.stale);
#else
		put(&o, "soft -");
#endif
		break;
	}
	case 15:
		put_kv(&o, "tx", m->tx_bursts);
		put_kv(&o, " rf", m->rftx_ints);
		put_kv(&o, " pa", m->last_pa_ms);
		put_kv(&o, " ld", m->pa_lead_us);
		put_kv(&o, " on", m->pa_on_us);
		put_kv(&o, " rj", m->tx_rejected);
		put_kv(&o, " sk", s.rf_skipped);
		put_kv(&o, " na", s.rf_unarmed);
		put_kv(&o, " rb", s.rf_rx);
		break;
	default:
		return false;
	}
	*o.p = '\0';
	return true;
}

#endif	// CONFIG_DMR
