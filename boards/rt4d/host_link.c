// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D host link: KISS/SLIP framing over USART6 and the AX.25 helpers. Transport only; the radio backend owns
// the air interface (docs/spec/rt4d-aprs.md explains why the BK4819 cannot carry Bell 202 APRS).
#include "host_link.h"

#include <string.h>

#include "baseband_rt4d.h"

#define FEND	0xC0u
#define FESC	0xDBu
#define TFEND	0xDCu
#define TFESC	0xDDu

#define CMD_DATA	0x00u
#define CMD_TXDELAY	0x01u
#define CMD_PERSIST	0x02u
#define CMD_SLOTTIME	0x03u
#define CMD_TXTAIL	0x04u
#define CMD_FULLDUPLEX	0x05u
#define CMD_RETURN	0xFFu
// Vendor command (not in KISS): payload [1] enters the raw HF6853 recovery pass-through, [0] leaves it.
#define CMD_RT4D_PASSTHROUGH	0x0Eu
// Diagnostic build vendor commands: 0x0F [1] enters the clean K1<->HF6853 DMR update bridge (red LED);
// 0x0B "AT32" enters the resident K1 AT32 flash updater (never returns; resets after REBOOT). The KISS
// command byte's high nibble is the port and must be 0 here, so commands are limited to 0x00..0x0F.
#define CMD_RT4D_DMR_UPDATE	0x0Fu
#define CMD_RT4D_AT32_UPDATE	0x0Bu
// Vendor command (not in KISS): payload is one complete compact TLV fragment (rt4d_tlv.c).
#define CMD_RT4D_TLV		0x0Du
// Diagnostic bench hook: payload [1] = on/off, [2..5] = little-endian frequency in Hz.
// Starts/stops VFO auto-detect in the radio task (same path as a VFO FM tune) so the
// HF6853/USART3/calibration-RX path can be exercised from K1 without key presses.
#define CMD_RT4D_VFO_TEST	0x0Cu
// Diagnostic bench hook: payload [1] = on/off; mirrors raw HF6853 bytes to K1 (no framing).
#define CMD_RT4D_BB_SNIFF	0x0Au
// Diagnostic on-chip receive simulator: payload [mode] [flags] [optional hz LE32].
#define CMD_RT4D_SIM		0x09u

#if defined(RT4D_K1_UPDATE)
extern void rt4d_updater_entry(void) __attribute__((noreturn));
extern void rt4d_baseband_dmr_update_enter(void);
extern void rt4d_diag_vfo_test(bool on, uint32_t hz);
extern void rt4d_diag_sim(uint8_t mode, uint8_t flags, uint32_t hz);
#endif

#define RX_RING_SIZE	512u
#define RX_RING_MASK	(RX_RING_SIZE - 1u)

static volatile uint8_t rx_ring[RX_RING_SIZE];
static volatile uint16_t rx_head, rx_tail;

static uint8_t frame[RT4D_HOST_TLV_MAX + 1u];	// command byte + payload (TLV fragments up to 612 bytes)
static size_t frame_len;
static bool in_frame;
static bool escaped;

static rt4d_host_send_cb send_cb;
static rt4d_host_frame_cb frame_cb;
static void *frame_ctx;
static rt4d_host_tlv_cb tlv_cb;
static void *tlv_ctx;
static bool enabled;

static uint8_t txdelay = 30u;	// 10 ms units
static uint8_t persistence = 63u;
static uint8_t slottime = 10u;
static uint8_t txtail = 5u;

// ---------------------------------------------------------------------------------------------------------------
// KISS / SLIP

_Static_assert((CMD_RT4D_DMR_UPDATE & ~0x0Fu) == 0u, "KISS command must fit the low nibble");
_Static_assert((CMD_RT4D_AT32_UPDATE & ~0x0Fu) == 0u, "KISS command must fit the low nibble");

static void dispatch(void)
{
	if (frame_len == 0u) {
		return;
	}
	uint8_t port = (uint8_t)(frame[0] >> 4);
	uint8_t cmd = (uint8_t)(frame[0] & 0x0Fu);
	if (port != 0u) {
		return;
	}
	switch (cmd) {
	case CMD_DATA:
		if (frame_len > 1u && frame_cb != NULL) {
			frame_cb(frame + 1u, frame_len - 1u, frame_ctx);
		}
		break;
	case CMD_TXDELAY:
		if (frame_len >= 2u) txdelay = frame[1];
		break;
	case CMD_PERSIST:
		if (frame_len >= 2u) persistence = frame[1];
		break;
	case CMD_SLOTTIME:
		if (frame_len >= 2u) slottime = frame[1];
		break;
	case CMD_TXTAIL:
		if (frame_len >= 2u) txtail = frame[1];
		break;
	case CMD_FULLDUPLEX:
		(void)0;
		break;
	case CMD_RT4D_PASSTHROUGH:
		if (frame_len >= 2u) {
			rt4d_baseband_passthrough(frame[1] != 0u);
		}
		break;
	case CMD_RT4D_DMR_UPDATE:
#if defined(RT4D_K1_UPDATE)
		if (frame_len >= 2u && frame[1] != 0u) {
			rt4d_baseband_dmr_update_enter();
		}
#endif
		break;
	case CMD_RT4D_AT32_UPDATE:
#if defined(RT4D_K1_UPDATE)
		if (frame_len == 5u && frame[1] == 'A' && frame[2] == 'T' && frame[3] == '3' && frame[4] == '2') {
			rt4d_updater_entry();	// fixed .updater start; does not return
		}
#endif
		break;
	case CMD_RT4D_TLV:
		if (frame_len > 1u && tlv_cb != NULL) {
			tlv_cb(frame + 1u, frame_len - 1u, tlv_ctx);
		}
		break;
	case CMD_RT4D_VFO_TEST:
#if defined(RT4D_K1_UPDATE)
		if (frame_len >= 6u) {
			uint32_t hz = (uint32_t)frame[2] | ((uint32_t)frame[3] << 8) |
				      ((uint32_t)frame[4] << 16) | ((uint32_t)frame[5] << 24);
			rt4d_diag_vfo_test(frame[1] != 0u, hz);
		}
#endif
		break;
	case CMD_RT4D_BB_SNIFF:
#if defined(RT4D_K1_UPDATE)
		if (frame_len >= 2u) {
			rt4d_baseband_sniff(frame[1] != 0u);
		}
#endif
		break;
	case CMD_RT4D_SIM:
#if defined(RT4D_K1_UPDATE)
		if (frame_len >= 3u) {
			uint32_t hz = 145500000u;
			if (frame_len >= 7u) {
				hz = (uint32_t)frame[3] | ((uint32_t)frame[4] << 8) |
				     ((uint32_t)frame[5] << 16) | ((uint32_t)frame[6] << 24);
			}
			rt4d_diag_sim(frame[1], frame[2], hz);
		}
#endif
		break;
	case CMD_RETURN:
		// The host asking for command mode must not silently cut the link; the UI owns that.
		break;
	default:
		break;
	}
}

static void parse_byte(uint8_t b)
{
	if (b == FEND) {
		if (in_frame && frame_len > 0u) {
			dispatch();
		}
		in_frame = true;
		escaped = false;
		frame_len = 0u;
		return;
	}
	if (!in_frame) {
		return;
	}
	if (b == FESC) {
		escaped = true;
		return;
	}
	if (escaped) {
		escaped = false;
		if (b == TFEND) {
			b = FEND;
		} else if (b == TFESC) {
			b = FESC;
		}
	}
	if (frame_len < sizeof(frame)) {
		frame[frame_len++] = b;
	} else {
		in_frame = false;
		frame_len = 0u;
	}
}

void rt4d_host_feed(const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		uint16_t next = (uint16_t)((rx_head + 1u) & RX_RING_MASK);
		if (next == rx_tail) {
			return;	// the main loop is not keeping up; drop the rest
		}
		rx_ring[rx_head] = data[i];
		rx_head = next;
	}
}

// ---------------------------------------------------------------------------------------------------------------
// AX.25

uint16_t rt4d_ax25_fcs(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFFu;
	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (uint8_t bit = 0; bit < 8u; bit++) {
			crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
		}
	}
	return (uint16_t)~crc;
}

size_t rt4d_hdlc_stuff(const uint8_t *in, size_t len, uint8_t *out, size_t cap)
{
	size_t bytes = 0;
	uint8_t bitpos = 0;
	uint8_t ones = 0;

	memset(out, 0, cap);
	for (size_t i = 0; i < len; i++) {
		for (int8_t b = 7; b >= 0; b--) {
			uint8_t bit = (uint8_t)((in[i] >> b) & 1u);
			if (bytes >= cap) {
				return 0u;
			}
			out[bytes] |= (uint8_t)(bit << (7 - bitpos));
			if (++bitpos == 8u) {
				bitpos = 0;
				bytes++;
			}
			if (bit != 0u) {
				if (++ones == 5u) {
					if (bytes >= cap) {
						return 0u;
					}
					// bitpos is the position of the stuffed zero in the current byte
					if (++bitpos == 8u) {
						bitpos = 0;
						bytes++;
					}
					ones = 0;
				}
			} else {
				ones = 0;
			}
		}
	}
	return bytes + (bitpos != 0u ? 1u : 0u);
}

// ---------------------------------------------------------------------------------------------------------------
// Transport

#if !defined(RT4D_HOST_TEST)

#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "hal_watchdog.h"
#include "at32f423.h"
#include "FreeRTOS.h"
#include "task.h"

// The host link must be serviced even when the radio task is off or saving, so it gets its own task.
// 5 ms is far below a KISS command's timing and costs nothing while idle.
static void host_task(void *arg)
{
	(void)arg;
	uint32_t last = 0;
	for (;;) {
		if (rt4d_baseband_passthrough_active()) {
			rt4d_baseband_bridge_pump();
			vTaskDelay(pdMS_TO_TICKS(1));
			continue;
		}
		uint32_t now = hal_millis();
		if ((uint32_t)(now - last) > 2000u && !rt4d_baseband_sniff_active()) {
			last = now;
			for (const char *m = "\r\n#K1\r\n"; *m != 0; m++) {
				at32_uart_put(USART6, (uint8_t)*m);
			}
		}
		rt4d_host_poll();
		if (rt4d_baseband_sniff_active()) {
			if (rt4d_baseband_sniff_pump()) {
				taskYIELD();
			} else {
				vTaskDelay(pdMS_TO_TICKS(1));
			}
			continue;
		}
		vTaskDelay(pdMS_TO_TICKS(rt4d_baseband_passthrough_active() ? 1 : 5));
	}
}

static bool host_task_started;

static void uart_send(const uint8_t *data, size_t len, void *ctx)
{
	(void)ctx;
	for (size_t i = 0; i < len; i++) {
		at32_uart_put(USART6, data[i]);
	}
}

#if defined(RT4D_K1_ECHO)
// Bounded TX: if the peripheral is misconfigured, a diagnostic must print nothing rather than hang the boot.
static void echo_put(uint8_t c)
{
	for (uint32_t i = 0; i < 200000u && (USART6->STS & USART_STS_TDBE) == 0u; i++) {
	}
	USART6->DT = c;
}

static void echo_text(const char *s)
{
	for (; *s != 0; s++) {
		echo_put((uint8_t)*s);
	}
}

static void echo_hex32(uint32_t v)
{
	static const char hex[] = "0123456789ABCDEF";
	echo_put('0');
	echo_put('x');
	for (int shift = 28; shift >= 0; shift -= 4) {
		echo_put((uint8_t)hex[(v >> shift) & 0xFu]);
	}
}

// Phase 1: poll STS/DT with USART6_IRQn still disabled. Any byte here proves PA11/PA12, MUX8, the pull-up and the
// 115200 divisor without involving the vector table or FreeRTOS. Phase 2 turns the interrupt on, so the same boot
// says whether the NVIC path works too.
void rt4d_k1_echo_boot(void)
{
	echo_text("\r\n#K1ECHO\r\n");
	echo_text("#REG BAUDR=");
	echo_hex32(USART6->BAUDR);
	echo_text(" CTRL1=");
	echo_hex32(USART6->CTRL1);
	echo_text(" MUXH=");
	echo_hex32(GPIOA->MUXH);
	echo_text(" PULL=");
	echo_hex32(GPIOA->PULL);
	echo_text(" CFGR=");
	echo_hex32(GPIOA->CFGR);
	echo_text(" IDT=");
	echo_hex32(GPIOA->IDT);
	echo_text("\r\n");

	// 10 s, long enough for a host that attaches after the reset. A progress line every 2 s includes the live STS
	// and the pin levels, so a listener that opens late still gets the register state.
	uint32_t start = hal_millis();
	uint32_t count = 0;
	uint32_t tick = start;
	while ((uint32_t)(hal_millis() - start) < 10000u) {
#if CONFIG_WATCHDOG
		hal_watchdog_feed();
#endif
		uint32_t now = hal_millis();
		uint32_t st = USART6->STS;
		if ((st & (USART_STS_RDBF | USART_STS_ROERR | USART_STS_FERR | USART_STS_NERR)) != 0u) {
			uint8_t b = (uint8_t)USART6->DT;	// reading STS then DT clears RDBF and the error flags
			echo_text("P ");
			echo_hex32(st);
			echo_text(" ");
			echo_hex32(b);
			echo_text("\r\n");
			count++;
			continue;
		}
		if ((uint32_t)(now - tick) >= 2000u) {
			tick = now;
			echo_text("#POLL ");
			echo_hex32(now - start);
			echo_text(" STS=");
			echo_hex32(st);
			echo_text(" IDT=");
			echo_hex32(GPIOA->IDT);
			echo_text("\r\n");
		}
	}
	echo_text("#POLL_END ");
	echo_hex32(count);
	echo_text("\r\n");
	NVIC_EnableIRQ(USART6_IRQn);
	echo_text("#IRQ_ON\r\n");
}
#endif

// One byte per interrupt. Reading STS then DT clears RDBF and the error flags (platform/at32f423/uart.c).
void USART6_IRQHandler(void)
{
#if defined(RT4D_K1_ECHO)
	uint32_t st = USART6->STS;
	uint8_t b = (uint8_t)USART6->DT;
	echo_text("I ");
	echo_hex32(st);
	echo_text(" ");
	echo_hex32(b);
	echo_text("\r\n");
#else
	int32_t c = at32_uart_take(USART6);
	if (c >= 0) {
		uint8_t b = (uint8_t)c;
		if (rt4d_baseband_passthrough_active()) {
			// Raw bridge: queue the host's byte; the host task forwards it to USART3 unparsed.
			rt4d_baseband_passthrough_host_byte(b);
			return;
		}
		rt4d_host_feed(&b, 1u);
	}
#endif
}

#else

static void uart_send(const uint8_t *data, size_t len, void *ctx)
{
	(void)data;
	(void)len;
	(void)ctx;
}

#endif

// ---------------------------------------------------------------------------------------------------------------
// Public

void rt4d_host_init(rt4d_host_send_cb send, rt4d_host_frame_cb on_frame, void *ctx)
{
	send_cb = send != NULL ? send : uart_send;
	frame_cb = on_frame;
	frame_ctx = ctx;
	tlv_cb = NULL;
	tlv_ctx = NULL;
	rx_head = rx_tail = 0u;
	frame_len = 0u;
	in_frame = false;
	escaped = false;
	enabled = false;
}

void rt4d_host_enable(bool on)
{
#if !defined(RT4D_HOST_TEST)
	if (on == enabled) {
		return;
	}
	if (on) {
		at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
		at32_pin_rx(GPIOA, AT32_PIN(12), RT4D_AF_USART6, AT32_PULL_UP);
		at32_uart_start(USART6, 115200, true);
#if !defined(RT4D_K1_ECHO)
		// The echo build enables the IRQ only after its poll phase, so phase 1 runs with no interrupt at all.
		NVIC_EnableIRQ(USART6_IRQn);
		if (!host_task_started) {
			host_task_started = xTaskCreate(host_task, "k1", 256, NULL, 1, NULL) == pdPASS;
		}
#endif
	} else {
		USART6->CTRL1 &= ~(USART_CTRL1_REN | USART_CTRL1_RDBFIEN);
		// PA12 is PTT again: input with a pull-up, exactly as the keypad driver expects.
		at32_pin_in(GPIOA, AT32_PIN(12), AT32_PULL_UP);
	}
#endif
	enabled = on;
}

bool rt4d_host_enabled(void)
{
	return enabled;
}

void rt4d_host_poll(void)
{
#if defined(RT4D_K1_ECHO)
	// The echo build has no KISS path: print a heartbeat instead, so a listener that attaches late still proves
	// the application is running and what PA11/PA12 read.
	static uint32_t last;
	uint32_t now = hal_millis();
	if ((uint32_t)(now - last) >= 2000u) {
		last = now;
		echo_text("#ALIVE ");
		echo_hex32(now);
		echo_text(" B=");
		echo_hex32(USART6->BAUDR);
		echo_text(" C=");
		echo_hex32(USART6->CTRL1);
		echo_text(" I=");
		echo_hex32(GPIOA->IDT);
		echo_text("\r\n");
	}
#else
	while (rx_tail != rx_head) {
		uint8_t b = rx_ring[rx_tail];
		rx_tail = (uint16_t)((rx_tail + 1u) & RX_RING_MASK);
		parse_byte(b);
	}
#endif
}

static void send_kiss(uint8_t cmd, const uint8_t *data, size_t len)
{
	static uint8_t out[96];
	size_t used = 0;

	if (send_cb == NULL) {
		return;
	}
	// Emit through a small staging buffer so a large frame does not need a large stack.
	for (size_t i = 0; i < len + 2u; i++) {
		uint8_t b;
		if (i == 0u) {
			b = FEND;
		} else if (i == 1u) {
			b = cmd;
		} else {
			b = data[i - 2u];
		}
		if (i >= 2u && b == FEND) {
			out[used++] = FESC;
			b = TFEND;
		} else if (i >= 2u && b == FESC) {
			out[used++] = FESC;
			b = TFESC;
		}
		out[used++] = b;
		if (used >= sizeof(out) - 4u) {
			send_cb(out, used, frame_ctx);
			used = 0;
		}
	}
	out[used++] = FEND;
	send_cb(out, used, frame_ctx);
}

void rt4d_host_send_frame(const uint8_t *ax25, size_t len)
{
	if (ax25 == NULL || len == 0u) {
		return;
	}
	send_kiss(CMD_DATA, ax25, len);
}

void rt4d_host_set_tlv_handler(rt4d_host_tlv_cb cb, void *ctx)
{
	tlv_cb = cb;
	tlv_ctx = ctx;
}

bool rt4d_host_send_tlv(const uint8_t *tlv, size_t len)
{
	if (tlv == NULL || len == 0u || len > RT4D_HOST_TLV_MAX) {
		return false;
	}
	send_kiss(CMD_RT4D_TLV, tlv, len);
	return true;
}
