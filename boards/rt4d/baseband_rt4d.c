// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D DMR baseband frames (hardware-rt4d.md, "DMR baseband"): the frame layout and checksum measured on the wire,
// and the PB1 power order. Interoperability facts; the implementation is original.
#include <string.h>
#include "baseband_rt4d.h"
#include "audio_bridge.h"
#if !defined(RT4D_HOST_TEST)
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#endif

#define HDR	4u	// start, command and the two command bytes

void rt4d_baseband_power_on(void)
{
#if !defined(RT4D_HOST_TEST)
	at32_pin_out(GPIOB, AT32_PIN(1), false, false);
	hal_delay_ms(200);
	at32_pin_write(GPIOB, AT32_PIN(1), true);
#endif
}

static uint16_t fold(uint32_t sum)
{
	while ((sum >> 16) != 0) {
		sum = (sum & 0xFFFFu) + (sum >> 16);
	}
	return (uint16_t)~sum;
}

uint16_t rt4d_baseband_sum(const uint8_t *frame, uint16_t len)
{
	uint32_t sum = 0;
	uint16_t i = 0;
	for (; i + 1u < len; i += 2u) {
		sum += (uint16_t)((uint16_t)frame[i] << 8 | frame[i + 1u]);
	}
	if (i < len) {
		sum += (uint32_t)frame[i] << 8;
	}
	return fold(sum);
}

uint16_t rt4d_baseband_build(uint8_t *out, uint8_t cmd, uint8_t b2, uint8_t b3,
			     const void *payload, uint16_t len)
{
	out[0] = RT4D_BB_START;
	out[1] = cmd;
	out[2] = b2;
	out[3] = b3;
	out[4] = 0xFFu;	// the sum counts these as 0xFFFF
	out[5] = 0xFFu;
	out[6] = (uint8_t)(len >> 8);
	out[7] = (uint8_t)len;
	if (len != 0) {
		memcpy(out + HDR + 4u, payload, len);
	}
	out[HDR + 4u + len] = RT4D_BB_END;
	uint16_t n = (uint16_t)(len + RT4D_BB_OVERHEAD);
	uint16_t sum = rt4d_baseband_sum(out, n);
	out[4] = (uint8_t)(sum >> 8);
	out[5] = (uint8_t)sum;
	return n;
}

bool rt4d_baseband_parse(const uint8_t *frame, uint16_t len, uint8_t *cmd, uint8_t *b2,
			 uint8_t *b3, const uint8_t **payload, uint16_t *payload_len)
{
	if (len < RT4D_BB_OVERHEAD || frame[0] != RT4D_BB_START) {
		return false;
	}
	uint16_t n = (uint16_t)((uint16_t)frame[6] << 8 | frame[7]);
	if (n > RT4D_BB_MAX_PAYLOAD || n + RT4D_BB_OVERHEAD > len) {
		return false;
	}
	if (frame[HDR + 4u + n] != RT4D_BB_END) {
		return false;
	}
	uint16_t sent = (uint16_t)((uint16_t)frame[4] << 8 | frame[5]);
	uint32_t sum = 0;
	uint16_t i = 0;
	for (; i + 1u < n + RT4D_BB_OVERHEAD; i += 2u) {
		sum += i == 4u ? 0xFFFFu : (uint16_t)((uint16_t)frame[i] << 8 | frame[i + 1u]);
	}
	if (i < n + RT4D_BB_OVERHEAD) {
		sum += (uint32_t)frame[i] << 8;
	}
	if (sent != fold(sum)) {
		return false;
	}
	*cmd = frame[1];
	*b2 = frame[2];
	*b3 = frame[3];
	*payload = frame + HDR + 4u;
	*payload_len = n;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The link (hardware only; the host test compiles just the frame code above)

#if !defined(RT4D_HOST_TEST)

#if defined(RT4D_BB_TRACE)
// Diagnostic only: mirror every HF6853 frame to the K1 port (USART6 TX, PA11, 115200 8N1) as
// "T/R <ms> <hex>". Build with BB_TRACE=y; the normal image does not compile this in.
static void trace_init(void)
{
	at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
	at32_uart_start(USART6, 115200, true);
	for (const char *m = "#TRACE\r\n"; *m != 0; m++) {
		at32_uart_put(USART6, (uint8_t)*m);
	}
}

static void trace_hex(char dir, const uint8_t *f, uint16_t n)
{
	static const char hex[] = "0123456789abcdef";
	char line[8];
	uint32_t ms = hal_millis();
	line[0] = dir;
	line[1] = ' ';
	for (uint8_t i = 0; i < 6u; i++) {
		line[2u + i] = hex[(ms >> (4u * (5u - i))) & 0x0Fu];
	}
	line[8] = ' ';
	for (uint8_t i = 0; i < 8u; i++) {
		at32_uart_put(USART6, (uint8_t)line[i]);
	}
	for (uint16_t i = 0; i < n; i++) {
		at32_uart_put(USART6, (uint8_t)hex[f[i] >> 4]);
		at32_uart_put(USART6, (uint8_t)hex[f[i] & 0x0Fu]);
	}
	at32_uart_put(USART6, '\r');
	at32_uart_put(USART6, '\n');
}
#else
#define trace_init() do { } while (0)
#define trace_hex(dir, f, n) do { (void)(dir); (void)(f); (void)(n); } while (0)
#endif

#define RX_RING	512u

static volatile uint8_t rx_ring[RX_RING];
static volatile uint16_t rx_head, rx_tail;
static uint8_t rx_frame[RT4D_BB_MAX_PAYLOAD + RT4D_BB_OVERHEAD];
static uint16_t rx_len;
/* Only the first bytes of the last reply are consumed (B5 extended ACK free count is byte 0); keeping a
 * full RT4D_BB_MAX_PAYLOAD copy cost 512 B of RAM beside the audio/P25 buffers. */
#define LAST_REPLY_BYTES 16u
static uint8_t last_cmd;
static uint8_t last_payload[LAST_REPLY_BYTES];
static uint16_t last_len;
static volatile uint32_t replies;
static volatile uint32_t diag_rx_bytes, diag_rx_errors, diag_tap_magic, diag_d106, diag_d108, diag_tap_bad;
static volatile bool diag_sniff;
static volatile uint32_t diag_sniff_bytes;
static volatile bool reply_wait;
static volatile bool reply_wait_hit;
static volatile uint8_t reply_wait_cmd;
static volatile bool pt_active;
static volatile bool pt_clean;
static volatile bool pt_ready;	// false while the HF6853 is held in reset: drop host bytes, keep pacing
static volatile uint32_t pt_last_ms;
// Raw bridge queues: the interrupts only push bytes, so neither side can overrun the other when a
// burst of back-to-back bytes arrives. The K1 host task drains both through rt4d_baseband_bridge_pump().
#define PT_RING 512u
static volatile uint8_t pt_host_ring[PT_RING];
static volatile uint16_t pt_host_head, pt_host_tail;
static volatile uint8_t pt_mod_ring[PT_RING];
static volatile uint16_t pt_mod_head, pt_mod_tail;
static volatile uint32_t tap_seen;
// Symbol frame queue (radio task drains; baseband parser runs on the K1 host task or status poll)
#define TAP_FRAMES	4u
static uint8_t tap_frames[TAP_FRAMES][RT4D_TAP_BYTES];
static volatile uint8_t tap_head, tap_tail, tap_count;
// Audio capture queue (10 ms / 80 mu-law bytes per D1 08 frame; 40 ms total).
#define AUDIO_FRAMES	4u
static uint8_t audio_frames[AUDIO_FRAMES][RT4D_AUDIO_SAMPLES];
static volatile uint8_t audio_head, audio_tail, audio_count;
static bool baseband_ready;

void USART3_IRQHandler(void)
{
	int32_t c = at32_uart_take(USART3);
	if (c == AT32_UART_ERROR) {
		diag_rx_errors++;
		return;
	}
	if (c < 0) {
		return;
	}
	diag_rx_bytes++;
	if (pt_active) {
		// Raw bridge: queue the HF6853's byte for the K1 host (pt_last_ms tracks host traffic only,
		// so a babbling module cannot keep the AT32 stuck in the bridge).
		uint16_t next = (uint16_t)((pt_mod_head + 1u) % PT_RING);
		if (next != pt_mod_tail) {
			pt_mod_ring[pt_mod_head] = (uint8_t)c;
			pt_mod_head = next;
		}
		return;
	}
	if (diag_sniff) {
		uint16_t next = (uint16_t)((pt_mod_head + 1u) % PT_RING);
		if (next != pt_mod_tail) {
			pt_mod_ring[pt_mod_head] = (uint8_t)c;
			pt_mod_head = next;
			diag_sniff_bytes++;
		}
	}
	uint16_t next = (uint16_t)((rx_head + 1u) % RX_RING);
	if (next != rx_tail) {
		rx_ring[rx_head] = (uint8_t)c;
		rx_head = next;
	}
}

void rt4d_baseband_init(void)
{
	trace_init();
	rt4d_baseband_power_on();
	// The HF6853 bootloader/application needs a few hundred ms after PB1 rises before it services 0x68
	// frames. The old code sent B0 immediately (or after 60 ms), so the first init sequence timed out and
	// VFO auto-detect ran with no symbol stream. Keep the boot wait here for every normal init.
	hal_delay_ms(250);
	at32_pin_af(GPIOA, AT32_PIN(7), RT4D_AF_USART3_TX, false);
	at32_pin_rx(GPIOA, AT32_PIN(6), RT4D_AF_USART3_RX, AT32_PULL_UP);
	at32_uart_start(USART3, 115200, true);
	NVIC_EnableIRQ(USART3_IRQn);
	rx_head = rx_tail = 0u;
	rx_len = 0u;
	replies = 0u;
	tap_head = tap_tail = tap_count = 0u;
	audio_head = audio_tail = audio_count = 0u;
	baseband_ready = true;
}

bool rt4d_baseband_ensure_init(void)
{
	if (baseband_ready) {
		return false;
	}
	rt4d_baseband_init();
	return true;
}

static bool take_frame(void)
{
	if (rx_len < 4u) {
		return false;
	}
	if (rx_frame[0] == RT4D_TAP_START) {
		if (rx_frame[1] != RT4D_TAP_START) {
			rx_len = 0u;
			return true;
		}
		uint16_t n = (uint16_t)((uint16_t)rx_frame[2] << 8 | rx_frame[3]);
		uint16_t total = (uint16_t)(n + 6u);
		if (n > RT4D_BB_MAX_PAYLOAD || rx_len < total) {
			return false;
		}
		if (rx_frame[4u + n] == 0x55u && rx_frame[5u + n] == 0xAAu && n >= 2u && rx_frame[4] == 0xD1u) {
			if (rx_frame[5] == 0x06u && n == 2u + RT4D_TAP_BYTES) {
				diag_d106++;
				if (tap_count < TAP_FRAMES) {
					memcpy(tap_frames[tap_head], rx_frame + 6u, RT4D_TAP_BYTES);
					tap_head = (uint8_t)((tap_head + 1u) % TAP_FRAMES);
					tap_count++;
					tap_seen++;
				}
			} else {
				uint8_t audio[RT4D_AUDIO_SAMPLES];
				if (rt4d_audio_tap_payload(rx_frame + 4u, n, audio)) {
					diag_d108++;
					if (audio_count < AUDIO_FRAMES) {
						memcpy(audio_frames[audio_head], audio, RT4D_AUDIO_SAMPLES);
						audio_head = (uint8_t)((audio_head + 1u) % AUDIO_FRAMES);
						audio_count++;
					}
				} else {
					diag_tap_bad++;
				}
			}
		} else {
			diag_tap_bad++;
		}
		rx_len = 0u;
		return true;
	}
	if (rx_len < RT4D_BB_OVERHEAD) {
		return false;
	}
	uint16_t n = (uint16_t)((uint16_t)rx_frame[6] << 8 | rx_frame[7]);
	uint16_t total = (uint16_t)(n + RT4D_BB_OVERHEAD);
	if (n > RT4D_BB_MAX_PAYLOAD || rx_len < total) {
		return false;
	}
	uint8_t cmd, b2, b3;
	const uint8_t *payload;
	uint16_t plen;
	if (rt4d_baseband_parse(rx_frame, total, &cmd, &b2, &b3, &payload, &plen)) {
		last_cmd = cmd;
		last_len = plen < LAST_REPLY_BYTES ? plen : (uint16_t)LAST_REPLY_BYTES;
		memcpy(last_payload, payload, last_len);
		trace_hex('R', rx_frame, total);
		replies++;
		if (reply_wait && cmd == reply_wait_cmd) {
			reply_wait_hit = true;
		}
	}
	rx_len = 0u;
	return true;
}

// A byte at a time; 0x68 or 5F 5F resynchronises a frame that lost its head.
static void feed(uint8_t b)
{
	if (b == RT4D_TAP_START) {
		diag_tap_magic++;
	}
	if (rx_len == 0u && b != RT4D_BB_START && b != RT4D_TAP_START) {
		return;
	}
	if (rx_len >= sizeof(rx_frame)) {
		rx_len = 0u;
		if (b == RT4D_BB_START || b == RT4D_TAP_START) {
			rx_frame[0] = b;
			rx_len = 1u;
		}
		return;
	}
	if (rx_len == 1u && rx_frame[0] == RT4D_TAP_START && b != RT4D_TAP_START) {
		rx_len = 0u;
		if (b == RT4D_BB_START || b == RT4D_TAP_START) {
			rx_frame[0] = b;
			rx_len = 1u;
		}
		return;
	}
	rx_frame[rx_len++] = b;
	if (rx_frame[0] == RT4D_TAP_START) {
		if (rx_len >= 4u) {
			take_frame();
		}
	} else if (rx_len >= RT4D_BB_OVERHEAD) {
		take_frame();
	}
}

void rt4d_baseband_sim_feed(const uint8_t *data, uint16_t len)
{
	if (data == NULL) {
		return;
	}
	for (uint16_t i = 0; i < len; i++) {
		feed(data[i]);
	}
}

bool rt4d_baseband_rx_pop(uint8_t out[RT4D_TAP_BYTES])
{
	if (tap_count == 0u) {
		return false;
	}
	memcpy(out, tap_frames[tap_tail], RT4D_TAP_BYTES);
	tap_tail = (uint8_t)((tap_tail + 1u) % TAP_FRAMES);
	tap_count--;
	return true;
}

bool rt4d_baseband_audio_pop(uint8_t out[RT4D_AUDIO_SAMPLES])
{
	if (audio_count == 0u) {
		return false;
	}
	memcpy(out, audio_frames[audio_tail], RT4D_AUDIO_SAMPLES);
	audio_tail = (uint8_t)((audio_tail + 1u) % AUDIO_FRAMES);
	audio_count--;
	return true;
}

static void passthrough_start(bool clean)
{
	static const uint8_t connect[5] = { 0x01u, 0xE0u, 0xFCu, 0x01u, 0x00u };
	pt_clean = clean;
	pt_ready = false;
	diag_sniff = false;
	pt_active = true;
	pt_last_ms = hal_millis();	// the bridge is live during the connect burst too; polling must not time it out
	pt_host_head = pt_host_tail = 0u;
	pt_mod_head = pt_mod_tail = 0u;
	rx_head = rx_tail = 0u;
	rx_len = 0u;
	// The BK7252 bootloader samples UART1 only briefly after reset, so have USART3 ready *before*
	// the PB1 release, then send the Beken connect frame immediately. The host may send it again;
	// the bootloader tolerates repeats (the OEM tool retries it too).
	if (!clean) {
		for (const char *m = "#PT\r\n"; *m != 0; m++) {
			at32_uart_put(USART6, (uint8_t)*m);
		}
	}
	at32_pin_af(GPIOA, AT32_PIN(7), RT4D_AF_USART3_TX, false);
	at32_pin_rx(GPIOA, AT32_PIN(6), RT4D_AF_USART3_RX, AT32_PULL_UP);
	at32_uart_start(USART3, 115200, true);
	NVIC_EnableIRQ(USART3_IRQn);
	rt4d_baseband_power_on();
	// The bootloader in the HF6853 samples UART1 for only a short window. In raw recovery mode the
	// AT32 sends the connect frame for ~1 s. In the clean DMR bridge the OEM tool is already retrying
	// its own connect frames (~4 ms apart); those are forwarded straight through by USART6_IRQHandler
	// (also during the 200 ms PB1 pulse), so do not write USART3 from this context as well: two
	// writers would interleave bytes in the transmit data register.
	if (!clean) {
		for (uint16_t n = 0; n < 100u; n++) {
			for (uint8_t i = 0; i < sizeof(connect); i++) {
				at32_uart_put(USART3, connect[i]);
			}
			hal_delay_ms(10);
		}
	}
	pt_ready = true;	// PB1 has been released; host bytes now pass through at their own pace
	if (!clean) {
		for (const char *m = "#PD\r\n"; *m != 0; m++) {
			at32_uart_put(USART6, (uint8_t)*m);
		}
	} else {
		at32_pin_write(GPIOA, AT32_PIN(13), true);	// red LED: DMR update bridge
		at32_pin_write(GPIOA, AT32_PIN(14), false);
	}
	pt_last_ms = hal_millis();
}

static void passthrough_stop(void)
{
	pt_active = false;
	pt_clean = false;
	pt_ready = false;
	pt_host_head = pt_host_tail = 0u;
	pt_mod_head = pt_mod_tail = 0u;
	rx_head = rx_tail = 0u;
	rx_len = 0u;
	at32_uart_start(USART3, 115200, true);
}

void rt4d_baseband_passthrough(bool on)
{
	if (on) {
		passthrough_start(false);
	} else {
		passthrough_stop();
	}
}

void rt4d_baseband_dmr_update_enter(void)
{
	passthrough_start(true);
}

void rt4d_baseband_dmr_update_exit(void)
{
	passthrough_stop();
}

// Called from the USART6 interrupt for each host byte while the bridge is active.
void rt4d_baseband_passthrough_host_byte(uint8_t b)
{
	if (!pt_active) {
		return;
	}
	pt_last_ms = hal_millis();
	if (!pt_ready) {
		// The HF6853 is still in reset (PB1 low): discard, so the frames that were queued during
		// the pulse do not flush back-to-back and overrun the bootloader's paced UART receiver.
		return;
	}
	uint16_t next = (uint16_t)((pt_host_head + 1u) % PT_RING);
	if (next != pt_host_tail) {
		pt_host_ring[pt_host_head] = b;
		pt_host_head = next;
	}
}

// Drain both bridge queues from the host task. USART TX is polled at line rate, interleaving the
// directions one byte at a time; a short grace wait picks up the next byte of a continuous stream.
void rt4d_baseband_bridge_pump(void)
{
	if (!pt_active) {
		return;
	}
	for (;;) {
		bool moved = false;
		if (pt_host_tail != pt_host_head) {
			uint8_t b = pt_host_ring[pt_host_tail];
			pt_host_tail = (uint16_t)((pt_host_tail + 1u) % PT_RING);
			at32_uart_put(USART3, b);
			moved = true;
		}
		if (pt_mod_tail != pt_mod_head) {
			uint8_t b = pt_mod_ring[pt_mod_tail];
			pt_mod_tail = (uint16_t)((pt_mod_tail + 1u) % PT_RING);
			at32_uart_put(USART6, b);
			moved = true;
		}
		if (moved) {
			continue;
		}
		uint32_t start = hal_micros();
		bool got = false;
		while ((uint32_t)(hal_micros() - start) < 300u) {
			if (pt_host_tail != pt_host_head || pt_mod_tail != pt_mod_head) {
				got = true;
				break;
			}
		}
		if (!got) {
			break;
		}
	}
}

bool rt4d_baseband_passthrough_active(void)
{
	return pt_active;
}

bool rt4d_baseband_passthrough_clean(void)
{
	return pt_active && pt_clean;
}

uint32_t rt4d_baseband_replies_count(void)
{
	return replies;
}

uint32_t rt4d_baseband_tap_seen_count(void)
{
	return tap_seen;
}

// Raw baseband sniff for bench work: mirror USART3 bytes to K1 (no framing, diag text muted
// by the radio task) while the normal parser keeps running. Uses the bridge's module ring.
void rt4d_baseband_sniff(bool on)
{
	if (on == diag_sniff) {
		return;
	}
	if (on) {
		if (pt_active) {
			return;
		}
		pt_mod_head = pt_mod_tail = 0u;
		diag_sniff_bytes = 0;
		diag_sniff = true;
	} else {
		diag_sniff = false;
		pt_mod_head = pt_mod_tail = 0u;
	}
}

bool rt4d_baseband_sniff_active(void)
{
	return diag_sniff;
}

uint32_t rt4d_baseband_sniff_bytes_count(void)
{
	return diag_sniff_bytes;
}

// Drain at most 64 sniff bytes to K1; true when any were sent.
bool rt4d_baseband_sniff_pump(void)
{
	if (!diag_sniff) {
		return false;
	}
	bool moved = false;
	for (uint16_t n = 0; n < 64u && pt_mod_tail != pt_mod_head; n++) {
		uint8_t b = pt_mod_ring[pt_mod_tail];
		pt_mod_tail = (uint16_t)((pt_mod_tail + 1u) % PT_RING);
		at32_uart_put(USART6, b);
		moved = true;
	}
	return moved;
}

uint32_t rt4d_baseband_rx_bytes_count(void) { return diag_rx_bytes; }
uint32_t rt4d_baseband_rx_errors_count(void) { return diag_rx_errors; }
uint32_t rt4d_baseband_tap_magic_count(void) { return diag_tap_magic; }
uint32_t rt4d_baseband_d106_count(void) { return diag_d106; }
uint32_t rt4d_baseband_d108_count(void) { return diag_d108; }
uint32_t rt4d_baseband_tap_bad_count(void) { return diag_tap_bad; }

void rt4d_baseband_poll(void)
{
	if (pt_active) {
		if (pt_clean) {
			at32_pin_write(GPIOA, AT32_PIN(13), true);
			at32_pin_write(GPIOA, AT32_PIN(14), false);
		}
		// Safety net: a host that walks away (or a finished flash) must not leave the link in raw mode.
		// The clean DMR update bridge reboots the radio on idle after a completed flash, leaving the
		// HF6853 bootloader timeout to reboot the module.
		uint32_t idle = (uint32_t)(hal_millis() - pt_last_ms);
		if (pt_clean ? (idle > 6000u) : (idle > 30000u)) {
			if (pt_clean) {
				NVIC_SystemReset();
			}
			passthrough_stop();
		}
		return;	// the USART3 interrupt forwards to USART6
	}
	while (rx_tail != rx_head) {
		uint8_t b = rx_ring[rx_tail];
		rx_tail = (uint16_t)((rx_tail + 1u) % RX_RING);
		feed(b);
	}
}

bool rt4d_baseband_send(const uint8_t *frame, uint16_t len, uint16_t timeout_ms)
{
	uint32_t start = hal_millis();

	// Wait for a reply carrying this command. An unsolicited frame (for example the
	// HF6853 boot notification 68 1A) must not satisfy the wait; otherwise the init
	// sequence races the HF6853 boot and the B0 reply is lost.
	reply_wait_cmd = frame[1];
	reply_wait_hit = false;
	reply_wait = true;
	trace_hex('T', frame, len);
	for (uint16_t i = 0; i < len; i++) {
		at32_uart_put(USART3, frame[i]);
	}
	while ((uint32_t)(hal_millis() - start) < timeout_ms) {
		rt4d_baseband_poll();
		if (reply_wait_hit) {
			reply_wait = false;
			return true;
		}
		hal_delay_ms(1);
	}
	reply_wait = false;
	return false;
}

bool rt4d_baseband_last_reply(uint8_t *cmd, const uint8_t **payload, uint16_t *len)
{
	if (replies == 0u) {
		return false;
	}
	if (cmd != NULL) {
		*cmd = last_cmd;
	}
	if (payload != NULL) {
		*payload = last_payload;
	}
	if (len != NULL) {
		*len = last_len;
	}
	return true;
}

#else

void rt4d_baseband_init(void) {}
bool rt4d_baseband_ensure_init(void) { return false; }
void rt4d_baseband_poll(void) {}
void rt4d_baseband_passthrough(bool on) { (void)on; }
bool rt4d_baseband_passthrough_active(void) { return false; }
bool rt4d_baseband_passthrough_clean(void) { return false; }
void rt4d_baseband_dmr_update_enter(void) {}
void rt4d_baseband_dmr_update_exit(void) {}
void rt4d_baseband_passthrough_host_byte(uint8_t b) { (void)b; }
void rt4d_baseband_bridge_pump(void) {}
uint32_t rt4d_baseband_rx_bytes_count(void) { return 0u; }
uint32_t rt4d_baseband_rx_errors_count(void) { return 0u; }
uint32_t rt4d_baseband_tap_magic_count(void) { return 0u; }
uint32_t rt4d_baseband_d106_count(void) { return 0u; }
uint32_t rt4d_baseband_d108_count(void) { return 0u; }
uint32_t rt4d_baseband_tap_bad_count(void) { return 0u; }
void rt4d_baseband_sniff(bool on) { (void)on; }
bool rt4d_baseband_sniff_active(void) { return false; }
uint32_t rt4d_baseband_sniff_bytes_count(void) { return 0u; }
bool rt4d_baseband_sniff_pump(void) { return false; }
uint32_t rt4d_baseband_replies_count(void) { return 0u; }
uint32_t rt4d_baseband_tap_seen_count(void) { return 0u; }
bool rt4d_baseband_send(const uint8_t *frame, uint16_t len, uint16_t timeout_ms)
{
	(void)frame; (void)len; (void)timeout_ms;
	return false;
}
bool rt4d_baseband_last_reply(uint8_t *cmd, const uint8_t **payload, uint16_t *len)
{
	(void)cmd; (void)payload; (void)len;
	return false;
}
bool rt4d_baseband_rx_pop(uint8_t out[RT4D_TAP_BYTES])
{
	(void)out;
	return false;
}
bool rt4d_baseband_audio_pop(uint8_t out[RT4D_AUDIO_SAMPLES])
{
	(void)out;
	return false;
}
void rt4d_baseband_sim_feed(const uint8_t *data, uint16_t len)
{
	(void)data;
	(void)len;
}

#endif
