// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The programming cable's UART as the host port (hal_stream.h): 115200 8N1 (docs/spec/hardware-dm32.md 3.1). UART0 or
// UART1, as the board sets HRC_HOST_UART. Receive by interrupt into a ring buffer. Transmit by interrupt too: the
// host link task (the only writer) hands its buffer to the TX FIFO threshold interrupt and sleeps until it is sent
// (tx_irq). Before the scheduler runs, and if the interrupt ever stops making progress, it polls the TX FIFO instead,
// sleeping a tick now and then (TX_BURST). The set-up and the receive interrupt's loop are shared with the boards'
// other UARTs (hrc_uart_*, e.g. a GPS).
#include "platform.h"
#include "hal_stream.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "app/rtos_static.h"

#define UART_FMT_RD(base, off)		REG32((base) + (off))
#define UART_FMT_WR(base, off, v)	(REG32((base) + (off)) = (v))
#include "uart_format.h"
#include "uart_idle.h"
#include "uart_batch.h"

#define UART_RBR	0x00u	// RBR / THR / DLL
#define UART_IER	0x04u	// IER / DLH
#define UART_FCR	0x08u	// IIR (read) / FCR (write)
#define UART_LSR	0x14u
#define UART_USR	0x7Cu

#define LSR_DR		0x01u
#define USR_TFNF	0x02u	// TX FIFO not full
#define IER_RX		0x05u	// received data + line status
#define IER_TX		0x82u	// PTIME + ETBEI: the TX FIFO threshold interrupt (FCR TX trigger: 4 characters)

#define BAUD		115200u
#define RX_SIZE		1024u	// power of two; MMDVM frames are at most 255 bytes, CPS writes 4 KB in 32-byte chunks
#define TX_SPIN		200000u	// per byte, about 2 ms at 168 MHz: a stalled UART gives up rather than hangs
#define TX_SLEEPS	20u	// per byte, in ticks, for a task that sleeps while the FIFO is full
// A full view is tens of kilobytes, seconds at 115200. Sent by spinning on the TX FIFO at the host task's priority, it
// kept the UI and idle tasks out during a DMR transmission until the hang check reset the radio, and the DMR tasks
// above it left the FIFO empty most of the time, so the link ran at a third of its speed. The polled path sleeps a
// tick every TX_BURST bytes once the FIFO is full: 64 bytes is about 5.6 ms, and the 16-byte FIFO (1.4 ms) outlasts
// the tick, so it costs no speed
#define TX_BURST	64u
#define TX_MS_PER_KB	100u	// a write's time-out: 1 KB takes 89 ms at 115200
// A board whose cable line can't take both directions at once sets HRC_HOST_TX_IDLE_MS: a write waits that long after
// the last received character (uart_idle.h, docs/spec/gotchas.md 16.5), TX_IDLE_MAX_MS at most. 50 ms is 576
// characters at 115200, inside the receive ring
#ifndef HRC_HOST_TX_IDLE_MS
#define HRC_HOST_TX_IDLE_MS	0u
#endif
#define TX_IDLE_MAX_MS	50u

#ifndef HRC_HOST_UART
#define HRC_HOST_UART	0
#endif
#if HRC_HOST_UART == 0
#define HOST_BASE	UART0_BASE
#define HOST_IRQ	IRQ_UART0
#elif HRC_HOST_UART == 1
#define HOST_BASE	UART1_BASE
#define HOST_IRQ	IRQ_UART1
#else
#error "HRC_HOST_UART must be 0 or 1"
#endif

#define U(off)		REG32(HOST_BASE + (off))
#define UB(base, off)	REG32((base) + (off))

static uint8_t rx_buf[RX_SIZE];
static volatile uint32_t rx_head, rx_tail;
static volatile uint32_t rx_overruns;	// the ring was full
static volatile uint32_t rx_line_errors;	// the UART flagged a character (FIFO overrun, parity, framing, break)
static volatile uint32_t rx_bytes;
static volatile uint32_t rx_good_ms;	// hal_millis() at the last byte with no line error (hrc_host_uart_last_rx)
static volatile bool rx_good_seen;
static volatile uint32_t tx_last_ms;	// hal_millis() at the last write (hrc_host_uart_last_tx)
static volatile bool tx_last_seen;
static volatile bool tx_busy;		// a write is under way: its end is still to come (hrc_host_uart_last_tx)
static volatile uint32_t rx_any_ms;	// hal_millis() at the last character, flagged or not (HRC_HOST_TX_IDLE_MS)
static volatile bool rx_any_seen;
static uint32_t tx_bytes;
static volatile uint32_t tx_stalls;	// a stall: the TX FIFO stayed full (hrc_uart_write), the rest of the write dropped
static uint32_t waits;			// wait_rx() calls: the host link task's heartbeat (one per pass, 5 ms at most)
// The write the TX interrupt is sending and what is left of it. Its end wakes the writer through rx_sem: the host link
// task is the only writer and the only reader, and wait_rx looks at the ring before it sleeps, so a wake meant for
// one side is never lost to the other (RAM is too tight on some boards for a task handle). tx_irq goes false for good
// if a write times out with nothing sent (then every write polls)
static const uint8_t *volatile tx_ptr;
static volatile uint32_t tx_left;
static bool tx_irq = true;
static SemaphoreHandle_t rx_sem;
static bool started;

// Every received character with its line status, from the interrupt. A board can override it to see bytes that aren't
// host traffic (a hand mic that shares the line)
__attribute__((weak)) void hrc_host_uart_rx_tap(uint8_t b, bool error)
{
	(void)b;
	(void)error;
}

void hrc_uart_setup(uint32_t base, uint32_t baud)
{
	// 84 MHz, 115200: 46 (45.6), 0.9 % slow; 9600: 547, 0.02 %
	(void)hrc_uart_format(base, hrc_uart_div(HRC_APB_HZ, baud));
}

void hrc_uart_rx_irq(uint32_t base, bool on)
{
	UB(base, UART_IER) = on ? IER_RX : 0;
}

void hrc_uart_rx_clear(uint32_t base)
{
	for (uint32_t i = 0; i < 64u && (UB(base, UART_LSR) & LSR_DR) != 0; i++) {
		(void)UB(base, UART_RBR);
	}
	(void)UB(base, UART_LSR);	// the error bits
	(void)UB(base, UART_USR);	// a busy-detect interrupt
}

uint32_t hrc_uart_rx_isr(uint32_t base, void (*rx)(uint8_t c, bool flagged))
{
	uint32_t n = 0;
	while (n < 64u) {
		uint32_t lsr = UB(base, UART_LSR);	// reading it clears the error bits: one read per character
		if ((lsr & LSR_DR) == 0) {
			break;
		}
		rx((uint8_t)UB(base, UART_RBR), hrc_uart_char_bad(lsr));
		n++;
	}
	(void)UB(base, UART_LSR);	// clears a line status interrupt
	(void)UB(base, UART_USR);	// clears a busy-detect interrupt
	return n;
}

// Polled receive and transmit of one character, for a loop that runs with interrupts off (the bridge to a second SoC)
bool hrc_uart_poll_rx(uint32_t base, uint8_t *c)
{
	if ((UB(base, UART_LSR) & LSR_DR) == 0) {
		return false;
	}
	*c = (uint8_t)UB(base, UART_RBR);
	return true;
}

// A task with interrupts on may sleep while the FIFO is full; an interrupt, a fault handler or a section with
// interrupts off (PSR.IE, bit 6) spins
static bool may_sleep(void)
{
	uint32_t psr;
	__asm__ volatile ("mfcr %0, psr" : "=r"(psr));
	return (psr & 0x40u) != 0 && !hrc_in_isr() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

// A spinning writer keeps the CPU for a whole reply: 1 KB is 90 ms at 115200. A host polling the debug link through a
// 3 s DMR transmission left the idle task out until the watchdog's hang check reset the radio. Sleeping a tick while
// the FIFO is full keeps the line just as busy (a CPS read is no slower)
size_t hrc_uart_write(uint32_t base, const uint8_t *buf, size_t len, volatile uint32_t *stalls)
{
	bool sleep = may_sleep();
	for (size_t i = 0; i < len; i++) {
		uint32_t tries = sleep ? TX_SLEEPS : TX_SPIN;
		while ((UB(base, UART_USR) & USR_TFNF) == 0) {
			if (--tries == 0) {
				(*stalls)++;
				return i;
			}
			if (sleep) {
				vTaskDelay(1);
			}
		}
		UB(base, UART_RBR) = buf[i];
	}
	return len;
}

bool hrc_uart_poll_tx(uint32_t base, uint8_t c)
{
	if ((UB(base, UART_USR) & USR_TFNF) == 0) {
		return false;
	}
	UB(base, UART_RBR) = c;
	return true;
}

static uint32_t isr_ms;	// hal_millis() once an interrupt, not per character: the clock's fold divides four times

static void host_rx(uint8_t b, bool flagged)
{
	hrc_host_uart_rx_tap(b, flagged);
	rx_any_ms = isr_ms;
	rx_any_seen = true;
	// A break or framing error is a held or disturbed line (a PTT press), not host data. Where RXD is also the PTT line
	// each transmit burst can arrive as a 0x00 with a framing error. Handed on, it read as the start of a CPS request.
	if (flagged) {
		rx_line_errors++;
		return;
	}
	rx_good_ms = isr_ms;
	rx_good_seen = true;
	uint32_t next = (rx_head + 1u) & (RX_SIZE - 1u);
	if (next != rx_tail) {
		rx_buf[rx_head] = b;
		rx_head = next;
	} else {
		rx_overruns++;
	}
	rx_bytes++;
}

// The TX FIFO is at its threshold or below: fill it from the write in progress; at its end the interrupt goes off and
// the writer wakes. Filling the FIFO above the threshold clears the interrupt
static void tx_fill(BaseType_t *woken)
{
	if ((U(UART_IER) & 0x02u) == 0) {	// ETBEI off: no write in progress
		return;
	}
	(void)U(UART_FCR);	// IIR: reading it clears a THR-empty interrupt left with nothing to send
	while (tx_left != 0 && (U(UART_USR) & USR_TFNF) != 0) {
		U(UART_RBR) = *tx_ptr;
		tx_ptr = tx_ptr + 1;
		tx_left = tx_left - 1u;
		tx_bytes++;
	}
	if (tx_left == 0) {
		U(UART_IER) = IER_RX;
		xSemaphoreGiveFromISR(rx_sem, woken);
	}
}

static void uart_isr(void)
{
	BaseType_t woken = pdFALSE;
	isr_ms = hal_millis();
	if (hrc_uart_rx_isr(HOST_BASE, host_rx) != 0 && rx_sem != NULL) {
		xSemaphoreGiveFromISR(rx_sem, &woken);
	}
	tx_fill(&woken);
	portYIELD_FROM_ISR(woken);
}

// Divisor latch and 8N1, FIFOs reset, receive interrupt off (the caller enables it), retried while the host's bytes
// keep the UART busy. RAM code: the stub hand-over uses it
static HRC_RAMFUNC void set_div(uint32_t div)
{
	(void)hrc_uart_format(HOST_BASE, div);
}

void hrc_host_uart_init(void)
{
	// 84 MHz: 46 (0.9 % slow); 36 MHz: 20 (2.3 % slow)
	set_div(hrc_uart_div(HRC_APB_HZ, BAUD));
}

// Transmit holding register and shifter empty (LSR bit 6), with a bound so a dead UART can't hang the hand-over
HRC_RAMFUNC void hrc_host_uart_drain(void)
{
	for (uint32_t n = 2000000u; n != 0 && (U(UART_LSR) & 0x40u) == 0; n--) {
	}
}

HRC_RAMFUNC void hrc_host_uart_loader_div(void)
{
	set_div(hrc_uart_div(HRC_LOADER_APB_HZ, BAUD));
}

static bool start(void)
{
	if (started) {
		return true;
	}
	if (rx_sem == NULL) {
		rx_sem = RTOS_BINARY();
	}
	hrc_host_uart_init();
	rx_head = rx_tail = 0;
	hrc_irq_register(HOST_IRQ, uart_isr);
	hrc_uart_rx_irq(HOST_BASE, true);
	hrc_irq_enable(HOST_IRQ, true);
	started = true;
	return true;
}

static bool connected(void)
{
	return started;	// a UART can't tell whether a cable is there
}

static size_t rd(uint8_t *buf, size_t max)
{
	size_t n = 0;
	while (n < max && rx_tail != rx_head) {
		buf[n++] = rx_buf[rx_tail];
		rx_tail = (rx_tail + 1u) & (RX_SIZE - 1u);
	}
	return n;
}

// The receive interrupt comes every few characters and each one would wake the host link's task for a whole pass of
// its loop, every poll in it: about 1,900 passes a second while a host streams at 115200 (USRP voice over PPP), a
// third of the CPU, which a DMR transmission doesn't have (the hang check then reset the radio). So a pass waits
// while characters keep arriving: until a tick passes with none (a request has ended: its answer waits one tick), the
// ring holds RX_BATCH, or RX_BATCH_TICKS have gone. At full rate that is a pass every 4 ms with 46 characters; the
// ring holds 1024
#define RX_BATCH	256u
#define RX_BATCH_TICKS	4u

static uint32_t rx_held(void)
{
	return (rx_head - rx_tail) & (RX_SIZE - 1u);
}

static bool wait_rx(uint32_t timeout_ms)
{
	waits++;
	if (rx_tail == rx_head && rx_sem != NULL) {
		xSemaphoreTake(rx_sem, pdMS_TO_TICKS(timeout_ms));
	}
	if (rx_tail == rx_head) {
		return false;
	}
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		uint32_t n = rx_held();
		for (uint32_t t = 0;; t++) {
			vTaskDelay(1);
			uint32_t now = rx_held();
			if (!hrc_uart_batch_more(n, now, t + 1, RX_BATCH_TICKS, RX_BATCH)) {
				break;
			}
			n = now;
		}
		// The interrupt gave the semaphore for each character of the batch: clear it, or the next wait returns at once
		// into an empty pass
		if (rx_sem != NULL) {
			xSemaphoreTake(rx_sem, 0);
		}
	}
	return true;
}

// Bytes to the TX FIFO, spinning while it is full; sleeping lets lower priority tasks in between (task context only)
static size_t put(const uint8_t *buf, size_t len, bool sleeping)
{
	uint32_t burst = 0;
	for (size_t i = 0; i < len; i++) {
		if (sleeping && ++burst > TX_BURST && (U(UART_USR) & USR_TFNF) == 0) {
			burst = 0;
			vTaskDelay(1);
		}
		uint32_t spins = TX_SPIN;
		while ((U(UART_USR) & USR_TFNF) == 0) {
			if (--spins == 0) {
				tx_stalls++;
				return i;
			}
		}
		U(UART_RBR) = buf[i];
		tx_bytes++;
	}
	return len;
}

// The write by the TX interrupt, the task asleep until it is sent; false if it timed out with nothing sent
static bool wr_irq(const uint8_t *buf, size_t len, size_t *sent)
{
	tx_ptr = buf;
	tx_left = len;
	U(UART_IER) = IER_RX | IER_TX;		// the FIFO is below its threshold: the interrupt comes at once
	TickType_t start = xTaskGetTickCount();
	TickType_t limit = pdMS_TO_TICKS((uint32_t)(len * TX_MS_PER_KB / 1024u) + 20u);
	while (tx_left != 0) {
		TickType_t gone = xTaskGetTickCount() - start;
		if (gone >= limit) {
			break;
		}
		(void)xSemaphoreTake(rx_sem, limit - gone);	// also woken by received bytes: look again
	}
	if (tx_left != 0) {
		taskENTER_CRITICAL();
		U(UART_IER) = IER_RX;
		uint32_t left = tx_left;
		tx_left = 0;
		taskEXIT_CRITICAL();
		*sent = len - left;
		if (left != 0) {
			tx_stalls++;
		}
		return left != len;
	}
	*sent = len;
	return true;
}

static void note_tx(void)
{
	tx_last_ms = hal_millis();
	tx_last_seen = true;
}

static size_t wr(const uint8_t *buf, size_t len)
{
	if (len == 0) {
		return 0;
	}
	bool rtos = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !hrc_in_isr() && rx_sem != NULL;
	if (HRC_HOST_TX_IDLE_MS != 0u && rtos) {
		uint32_t since = hal_millis();
		for (;;) {
			// The last character's time before the clock: read after it, a character arriving in between would look
			// 2^32 ms old and end the wait just as the host sends
			uint32_t last = rx_any_ms;
			bool seen = rx_any_seen;
			if (!hrc_uart_tx_wait(hal_millis(), last, seen, since, HRC_HOST_TX_IDLE_MS, TX_IDLE_MAX_MS)) {
				break;
			}
			vTaskDelay(1);
		}
	}
	// The whole write counts as the radio sending, from its first byte to its last, so a host that sends meanwhile and
	// then clamps the line is still seen as a clamp after the radio's send (shared_ptt.h)
	tx_busy = true;
	note_tx();
	size_t sent = 0;
	bool done = false;
	if (rtos && tx_irq) {
		done = wr_irq(buf, len, &sent);
		if (!done) {
			tx_irq = false;		// no byte went: this UART doesn't interrupt as expected, poll from now on
		}
	}
	if (!done) {
		sent = put(buf, len, rtos);
	}
	note_tx();
	tx_busy = false;
	return sent;
}

void hrc_host_uart_put_polled(const char *s)
{
	size_t n = 0;
	while (s[n] != 0) {
		n++;
	}
	(void)put((const uint8_t *)s, n, false);
}

uint32_t hrc_host_uart_overruns(void)
{
	return rx_overruns;
}

uint32_t hrc_host_uart_line_errors(void)
{
	return rx_line_errors;
}

void hrc_host_uart_traffic(hrc_uart_traffic_t *t)
{
	t->rx_bytes = rx_bytes;
	t->tx_bytes = tx_bytes;
	t->tx_stalls = tx_stalls;
	t->waits = waits;
	t->ier = (uint8_t)U(UART_IER);
}

const hal_stream_t hrc_host_uart_stream = {
	.start = start,
	.connected = connected,
	.read = rd,
	.wait_rx = wait_rx,
	.write = wr,
};

bool hrc_host_uart_last_rx(uint32_t *ms)
{
	*ms = rx_good_ms;
	return rx_good_seen;
}

bool hrc_host_uart_last_tx(uint32_t *ms)
{
	*ms = tx_busy ? hal_millis() : tx_last_ms;	// mid-write: sending now
	return tx_last_seen;
}
