// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the USB serial port: the debug console (console.c) and the bootloader dump.
//
// The USB device is the AT32F403A's full-speed device, register-compatible with the STM32F1 one: endpoint registers
// at 0x40005C00, a 512-byte packet buffer at 0x40006000 seen as 16-bit words on a 32-bit stride. Its 48 MHz clock is
// the internal oscillator, trimmed against the host's 1 ms frames by the ACC unit, as the stock firmware does it.
//
// Text both ways is the console. The dump is the console command "dump": once the console's output has gone out, the
// mic sends one binary stream (dump_bootloader.py skips any text before its first 8 bytes):
//   "BT01DUMP", u32 format (1), u32 section count, then per section:
//     tag[4], u32 address, u32 length, the bytes, u32 CRC-32 of the bytes
//   then "END!" and u32 total bytes sent before it. All little-endian, CRC-32 as zlib's.
// Then the PC sends "ack " and the CRC-32 it saved for the startup program, in 8 hex digits, and a CR; the mic shows
// whether that matches its own.
#include <string.h>
#include <stdio.h>
#include "hw.h"
#include "usbdump.h"
#include "console.h"

#define USB_BASE	0x40005C00u
#define EPR(n)		REG32(USB_BASE + 4u * (n))
#define USB_CNTR	REG32(USB_BASE + 0x40u)
#define USB_ISTR	REG32(USB_BASE + 0x44u)
#define USB_FNR		REG32(USB_BASE + 0x48u)	// frame number: moves when the PC sends frames
#define USB_DADDR	REG32(USB_BASE + 0x4Cu)
#define USB_BTABLE	REG32(USB_BASE + 0x50u)
#define USB_CFG		REG32(USB_BASE + 0x60u)	// AT32: bit 1 set = the internal D+ pull-up off (detached)
#define PMA		((volatile uint32_t *)0x40006000u)

#define CRM_APB1RST	REG32(0x40021010u)
#define CRM_APB2EN	REG32(0x40021018u)
#define CRM_APB1EN	REG32(0x4002101Cu)
#define CRM_MISC1	REG32(0x40021030u)
#define CRM_MISC2	REG32(0x40021054u)
#define ACC_CTRL1	REG32(0x40015804u)
#define ACC_C1		REG32(0x4001580Cu)
#define ACC_C2		REG32(0x40015810u)
#define ACC_C3		REG32(0x40015814u)
#define NVIC_ISER0	REG32(0xE000E100u)
#define NVIC_ICER0	REG32(0xE000E180u)
#define IRQ_USB		20u		// USB low priority (shared with CAN1 RX0)

// Endpoint register bits
#define EP_CTR_RX	0x8000u
#define EP_DTOG_RX	0x4000u
#define EP_STAT_RX	0x3000u
#define EP_SETUP	0x0800u
#define EP_TYPE		0x0600u
#define EP_KIND		0x0100u
#define EP_CTR_TX	0x0080u
#define EP_DTOG_TX	0x0040u
#define EP_STAT_TX	0x0030u
#define EP_EA		0x000Fu
#define EP_KEEP		(EP_CTR_RX | EP_SETUP | EP_TYPE | EP_KIND | EP_CTR_TX | EP_EA)
#define T_BULK		0x0000u
#define T_CTRL		0x0200u
#define T_INT		0x0600u
enum { S_DIS = 0, S_STALL = 1, S_NAK = 2, S_VALID = 3 };

// Packet buffer layout (byte addresses inside it): the table at 0, then the buffers
#define BUF0_TX	0x40u
#define BUF0_RX	0x80u
#define BUF1_TX	0xC0u	// bulk IN: console output, the dump
#define BUF2_TX	0x100u	// interrupt IN, the CDC notifications (never sent)
#define BUF3_RX	0x140u	// bulk OUT: what the PC types
#define RX64	0x8400u	// COUNT_RX: 2 blocks of 32 bytes
#define BT_ADDR_TX(e)	PMA[(e) * 4u + 0u]
#define BT_COUNT_TX(e)	PMA[(e) * 4u + 1u]
#define BT_ADDR_RX(e)	PMA[(e) * 4u + 2u]
#define BT_COUNT_RX(e)	PMA[(e) * 4u + 3u]

static void set_tx(unsigned e, unsigned s)
{
	uint32_t v = EPR(e) & (EP_KEEP | EP_STAT_TX);
	EPR(e) = (v ^ (s << 4)) | EP_CTR_RX | EP_CTR_TX;
}

static void set_rx(unsigned e, unsigned s)
{
	uint32_t v = EPR(e) & (EP_KEEP | EP_STAT_RX);
	EPR(e) = (v ^ (s << 12)) | EP_CTR_RX | EP_CTR_TX;
}

static void clr_ctr_rx(unsigned e)
{
	EPR(e) = (EPR(e) & EP_KEEP & ~EP_CTR_RX) | EP_CTR_TX;
}

static void clr_ctr_tx(unsigned e)
{
	EPR(e) = (EPR(e) & EP_KEEP & ~EP_CTR_TX) | EP_CTR_RX;
}

// An endpoint from whatever state to: this type and address, both data toggles 0, these states, no pending flags
static void ep_setup(unsigned e, uint32_t type, unsigned tx, unsigned rx)
{
	uint32_t v = EPR(e);
	uint32_t want = (rx << 12) | (tx << 4);	// toggles 0
	EPR(e) = type | e | ((v & (EP_DTOG_RX | EP_STAT_RX | EP_DTOG_TX | EP_STAT_TX)) ^ want);
}

static void pma_write(uint32_t at, const uint8_t *s, unsigned n)
{
	volatile uint32_t *p = PMA + at / 2u;
	for (unsigned i = 0; i < n; i += 2u) {
		uint32_t v = s[i];
		if (i + 1u < n) {
			v |= (uint32_t)s[i + 1u] << 8;
		}
		*p++ = v;
	}
}

static void pma_read(uint32_t at, uint8_t *d, unsigned n)
{
	volatile uint32_t *p = PMA + at / 2u;
	for (unsigned i = 0; i < n; i += 2u) {
		uint32_t v = *p++;
		d[i] = (uint8_t)v;
		if (i + 1u < n) {
			d[i + 1u] = (uint8_t)(v >> 8);
		}
	}
}

// ---- descriptors: a plain CDC-ACM serial port. VID/PID 1209:0001 is pid.codes' test ID, for test devices ----
static const uint8_t dev_desc[18] = {
	18, 1, 0x00, 0x02, 0x02, 0x00, 0x00, 64, 0x09, 0x12, 0x01, 0x00, 0x01, 0x01, 1, 2, 3, 1,
};
static const uint8_t cfg_desc[67] = {
	9, 2, 67, 0, 2, 1, 0, 0x80, 50,			// one configuration, two interfaces, 100 mA
	9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 0,		// interface 0: communications, ACM
	5, 0x24, 0x00, 0x10, 0x01,			// header 1.10
	5, 0x24, 0x01, 0x00, 1,				// call management: data on interface 1
	4, 0x24, 0x02, 0x02,				// ACM: line coding and serial state
	5, 0x24, 0x06, 0, 1,				// union: 0 controls 1
	7, 5, 0x82, 0x03, 8, 0, 255,			// EP2 IN interrupt
	9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,		// interface 1: data
	7, 5, 0x03, 0x02, 64, 0, 0,			// EP3 OUT bulk
	7, 5, 0x81, 0x02, 64, 0, 0,			// EP1 IN bulk
};
static const uint8_t str0[4] = {4, 3, 0x09, 0x04};
static uint8_t str_buf[2 + 2 * 26];	// strings 1-3 built on request, UTF-16

static unsigned str_make(unsigned idx)
{
	char s[26];
	if (idx == 1u) {
		strcpy(s, "RadioFoundry");
	} else if (idx == 2u) {
		strcpy(s, "BT01 mic console");
	} else {			// serial number: the chip's unique ID in hex
		const volatile uint32_t *uid = (const volatile uint32_t *)0x1FFFF7E8u;
		snprintf(s, sizeof s, "%08lX%08lX%08lX", (unsigned long)uid[0], (unsigned long)uid[1],
			 (unsigned long)uid[2]);
	}
	unsigned n = (unsigned)strlen(s);
	str_buf[0] = (uint8_t)(2u + 2u * n);
	str_buf[1] = 3;
	for (unsigned i = 0; i < n; i++) {
		str_buf[2u + 2u * i] = (uint8_t)s[i];
		str_buf[3u + 2u * i] = 0;
	}
	return str_buf[0];
}

// ---- endpoint 0 ----
static const uint8_t *c_ptr;
static uint16_t c_left;
static bool c_zlp, c_in, c_line;
static uint8_t pend_addr, config, line_coding[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8};	// 115200 8N1
static const uint8_t zero2[2];

static void ep0_next(void)
{
	unsigned n = c_left > 64u ? 64u : c_left;
	pma_write(BUF0_TX, c_ptr, n);
	BT_COUNT_TX(0) = n;
	c_ptr += n;
	c_left = (uint16_t)(c_left - n);
	set_tx(0, S_VALID);
}

static void ep0_reply(const void *d, unsigned len, unsigned wlen)
{
	if (len > wlen) {
		len = wlen;
	}
	c_ptr = d;
	c_left = (uint16_t)len;
	c_zlp = len < wlen && len % 64u == 0u;	// a short reply that ends on a full packet ends with an empty one
	c_in = true;
	ep0_next();
}

static void ep0_status_in(void)
{
	BT_COUNT_TX(0) = 0;
	c_in = false;
	set_tx(0, S_VALID);
}

// ---- the dump ----
typedef struct {
	const uint8_t *p;
	uint32_t n;
} seg_t;
#define NSEC 5
static uint8_t head[16], sec_head[NSEC][12], sec_crc[NSEC][4], tail[8];
static uint32_t ram_copy[16];		// USD (12 words), UID (3), flash size (1) copied with word reads
static uint32_t idcode;
static seg_t seg[2 + NSEC * 3 + 1];
static unsigned nseg, sidx;
static uint32_t soff, sent, total, boot_crc;
static volatile bool streaming, last_full, want_dump;
static volatile bool tx_busy, con_last_full;	// endpoint 1 has a packet out; the last console packet was full
static volatile uint8_t dump_state;	// 0 none, 1 sending, 2 sent, 3 saved (PC's CRC matches), 4 PC's CRC differs

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
	uint32_t c = 0xFFFFFFFFu;
	for (uint32_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int b = 0; b < 8; b++) {
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
		}
	}
	return ~c;
}

static void put32(uint8_t *o, uint32_t v)
{
	o[0] = (uint8_t)v;
	o[1] = (uint8_t)(v >> 8);
	o[2] = (uint8_t)(v >> 16);
	o[3] = (uint8_t)(v >> 24);
}

static void add_seg(const void *p, uint32_t n)
{
	seg[nseg].p = p;
	seg[nseg].n = n;
	nseg++;
	total += n;
}

static void add_section(unsigned i, const char *tag, uint32_t addr, const void *data, uint32_t len)
{
	memcpy(sec_head[i], tag, 4);
	put32(sec_head[i] + 4, addr);
	put32(sec_head[i] + 8, len);
	uint32_t c = crc32(data, len);
	put32(sec_crc[i], c);
	add_seg(sec_head[i], 12);
	add_seg(data, len);
	add_seg(sec_crc[i], 4);
	if (i == 0u) {
		boot_crc = c;
	}
}

static void dump_build(void)
{
	nseg = 0;
	total = 0;
	// Word reads into RAM for the small system areas; the startup program is read in place
	const volatile uint32_t *usd = (const volatile uint32_t *)0x1FFFF800u;
	for (unsigned i = 0; i < 12u; i++) {
		ram_copy[i] = usd[i];
	}
	const volatile uint32_t *uid = (const volatile uint32_t *)0x1FFFF7E8u;
	for (unsigned i = 0; i < 3u; i++) {
		ram_copy[12u + i] = uid[i];
	}
	ram_copy[15] = *(const volatile uint32_t *)0x1FFFF7E0u;
	idcode = REG32(0xE0042000u);

	memcpy(head, "BT01DUMP", 8);
	put32(head + 8, 1);
	put32(head + 12, NSEC);
	add_seg(head, 16);
	add_section(0, "BOOT", 0x08000000u, (const void *)0x08000000u, 0x4000u);
	add_section(1, "USD ", 0x1FFFF800u, &ram_copy[0], 48);
	add_section(2, "UID ", 0x1FFFF7E8u, &ram_copy[12], 12);
	add_section(3, "FSIZ", 0x1FFFF7E0u, &ram_copy[15], 4);
	add_section(4, "IDCD", 0xE0042000u, &idcode, 4);
	memcpy(tail, "END!", 4);
	put32(tail + 4, total);
	add_seg(tail, 8);
	sidx = 0;
	soff = 0;
	sent = 0;
}

static void con_tx_next(void);

// Next packet of the stream on endpoint 1 (from the interrupt, or the first one with interrupts off)
static void tx_next(void)
{
	if (!streaming) {
		return;
	}
	uint8_t b[64];
	unsigned n = 0;
	while (n < 64u && sidx < nseg) {
		uint32_t k = seg[sidx].n - soff;
		if (k > 64u - n) {
			k = 64u - n;
		}
		memcpy(b + n, seg[sidx].p + soff, k);
		n += k;
		soff += k;
		if (soff >= seg[sidx].n) {
			sidx++;
			soff = 0;
		}
	}
	if (n == 0u && !last_full) {
		streaming = false;
		dump_state = 2;
		con_last_full = false;
		con_tx_next();
		return;
	}
	pma_write(BUF1_TX, b, n);
	BT_COUNT_TX(1) = n;
	last_full = n == 64u;	// a stream that ends on a full packet gets an empty one after it
	sent += n;
	set_tx(1, S_VALID);
}

// Next packet of console output on endpoint 1 (from the interrupt, or with interrupts off). A burst that ends on a full
// packet gets an empty one after it, so the PC hands the bytes over at once
static void con_tx_next(void)
{
	uint8_t b[64];
	unsigned n = con_usb_take(b, 64);
	if (n == 0u && !con_last_full) {
		tx_busy = false;
		return;
	}
	pma_write(BUF1_TX, b, n);
	BT_COUNT_TX(1) = n;
	con_last_full = n == 64u;
	tx_busy = true;
	set_tx(1, S_VALID);
}

// ---- bus events ----
static volatile uint16_t n_resets;	// bus resets seen: the PC noticed the mic
static volatile uint8_t addr_set;

static void bus_reset(void)
{
	n_resets++;
	addr_set = 0;
	USB_BTABLE = 0;
	BT_ADDR_TX(0) = BUF0_TX;
	BT_COUNT_TX(0) = 0;
	BT_ADDR_RX(0) = BUF0_RX;
	BT_COUNT_RX(0) = RX64;
	ep_setup(0, T_CTRL, S_NAK, S_VALID);
	for (unsigned e = 1; e < 8u; e++) {
		ep_setup(e, T_BULK, S_DIS, S_DIS);
	}
	USB_DADDR = 0x80u;		// enabled, address 0
	config = 0;
	pend_addr = 0;
	c_in = c_line = false;
	streaming = false;
	tx_busy = con_last_full = false;
	con_usb_open(false);
	if (dump_state == 1u) {
		dump_state = 0;
	}
}

static void configure(void)
{
	BT_ADDR_TX(1) = BUF1_TX;
	BT_COUNT_TX(1) = 0;
	ep_setup(1, T_BULK, S_NAK, S_DIS);
	BT_ADDR_TX(2) = BUF2_TX;
	BT_COUNT_TX(2) = 0;
	ep_setup(2, T_INT, S_NAK, S_DIS);
	BT_ADDR_RX(3) = BUF3_RX;
	BT_COUNT_RX(3) = RX64;
	ep_setup(3, T_BULK, S_DIS, S_VALID);
	streaming = false;
	tx_busy = con_last_full = false;
}

static void ep0_stall(void)
{
	set_tx(0, S_STALL);
	set_rx(0, S_STALL);
}

static void setup(const uint8_t *s)
{
	uint8_t bm = s[0], req = s[1];
	uint16_t val = (uint16_t)(s[2] | s[3] << 8), wlen = (uint16_t)(s[6] | s[7] << 8);
	c_line = false;
	if (bm == 0x80u && req == 6u) {				// GET_DESCRIPTOR
		uint8_t type = (uint8_t)(val >> 8), idx = (uint8_t)val;
		if (type == 1u) {
			ep0_reply(dev_desc, sizeof dev_desc, wlen);
		} else if (type == 2u) {
			ep0_reply(cfg_desc, sizeof cfg_desc, wlen);
		} else if (type == 3u && idx == 0u) {
			ep0_reply(str0, sizeof str0, wlen);
		} else if (type == 3u && idx <= 3u) {
			ep0_reply(str_buf, str_make(idx), wlen);
		} else {
			ep0_stall();
			return;
		}
	} else if (bm == 0x00u && req == 5u) {			// SET_ADDRESS: takes effect after the status stage
		pend_addr = (uint8_t)(val & 0x7Fu);
		ep0_status_in();
	} else if (bm == 0x00u && req == 9u) {			// SET_CONFIGURATION
		config = (uint8_t)val;
		if (config != 0u) {
			configure();
		} else {
			con_usb_open(false);
		}
		ep0_status_in();
	} else if (bm == 0x80u && req == 8u) {			// GET_CONFIGURATION
		ep0_reply(&config, 1, wlen);
	} else if ((bm & 0x80u) != 0u && req == 0u) {		// GET_STATUS
		ep0_reply(zero2, 2, wlen);
	} else if (bm == 0x81u && req == 10u) {			// GET_INTERFACE
		ep0_reply(zero2, 1, wlen);
	} else if ((bm & 0x9Fu) <= 2u && (req == 1u || req == 3u || req == 11u)) {	// features, SET_INTERFACE
		ep0_status_in();
	} else if (bm == 0x21u && req == 0x20u) {		// SET_LINE_CODING: 7 bytes follow
		c_line = true;
	} else if (bm == 0xA1u && req == 0x21u) {		// GET_LINE_CODING
		ep0_reply(line_coding, sizeof line_coding, wlen);
	} else if (bm == 0x21u && req == 0x22u) {		// control lines: DTR on = a terminal opened the port
		con_usb_open(config != 0u && (val & 1u) != 0u);
		ep0_status_in();
	} else if (bm == 0x21u && req == 0x23u) {		// break
		ep0_status_in();
	} else {
		ep0_stall();
		return;
	}
	set_rx(0, S_VALID);
}

static void ep0(void)
{
	uint32_t r = EPR(0);
	if ((r & EP_CTR_RX) != 0u) {
		unsigned n = BT_COUNT_RX(0) & 0x3FFu;
		uint8_t d[64];
		if (n > 64u) {
			n = 64u;
		}
		pma_read(BUF0_RX, d, n);
		clr_ctr_rx(0);
		if ((r & EP_SETUP) != 0u) {
			setup(d);
		} else {
			if (c_line) {			// the line coding: kept, not used
				memcpy(line_coding, d, n < 7u ? n : 7u);
				c_line = false;
				ep0_status_in();
			}
			set_rx(0, S_VALID);
		}
	}
	if ((r & EP_CTR_TX) != 0u) {
		clr_ctr_tx(0);
		if (pend_addr != 0u) {
			USB_DADDR = 0x80u | pend_addr;
			addr_set = pend_addr;
			pend_addr = 0;
		}
		if (c_in && c_left != 0u) {
			ep0_next();
		} else if (c_in && c_zlp) {
			c_zlp = false;
			BT_COUNT_TX(0) = 0;
			set_tx(0, S_VALID);
		} else {
			c_in = false;
		}
	}
}

void USB_IRQHandler(void)
{
	uint32_t is = USB_ISTR;
	if ((is & (1u << 10)) != 0u) {			// bus reset
		USB_ISTR = 0xFFFFu & ~(1u << 10);
		bus_reset();
		return;
	}
	for (unsigned guard = 0; guard < 16u && ((is = USB_ISTR) & 0x8000u) != 0u; guard++) {
		unsigned e = is & 0xFu;
		if (e == 0u) {
			ep0();
		} else if (e == 1u) {
			clr_ctr_tx(1);
			if (streaming) {
				tx_next();
			} else {
				con_tx_next();
			}
		} else if (e == 3u) {
			unsigned n = BT_COUNT_RX(3) & 0x3FFu;
			uint8_t d[64];
			if (n > 64u) {
				n = 64u;
			}
			pma_read(BUF3_RX, d, n);
			clr_ctr_rx(3);
			con_usb_rx(d, n);
			set_rx(3, S_VALID);
		} else {
			clr_ctr_rx(e);
			clr_ctr_tx(e);
		}
	}
}

static bool usb_on;

void usb_init(void)
{
	// Started whatever the system clock: the USB clock is the internal 48 MHz oscillator, not the crystal
	// The 48 MHz clock, as stock: the internal oscillator at 48 MHz feeding USB, trimmed by the ACC unit
	CRM_MISC1 |= 1u << 25;
	CRM_MISC2 |= 1u << 9;
	CRM_MISC2 |= 1u << 8;
	CRM_APB2EN |= 1u << 22;		// ACC
	ACC_C1 = 7980;
	ACC_C2 = 8000;
	ACC_C3 = 8020;
	ACC_CTRL1 |= 2u;
	ACC_CTRL1 |= 1u;
	CRM_APB1EN |= 1u << 23;		// USB
	CRM_APB1RST |= 1u << 23;	// whatever the startup program left in it, gone
	CRM_APB1RST &= ~(1u << 23);
	USB_CFG |= 2u;			// detached while setting up
	USB_CNTR = 1u;			// reset held, power on
	delay_us(10);
	USB_CNTR = 0;
	USB_ISTR = 0;
	USB_BTABLE = 0;
	USB_DADDR = 0;
	bus_reset();
	USB_CNTR = (1u << 15) | (1u << 10);	// interrupts: transfers, bus reset
	NVIC_ISER0 = 1u << IRQ_USB;
	USB_CFG &= ~2u;			// attach: the host sees the mic
	usb_on = true;
}

void usb_stop(void)
{
	if (!usb_on) {
		return;
	}
	NVIC_ICER0 = 1u << IRQ_USB;
	USB_CFG |= 2u;
	USB_CNTR = 3u;
	usb_on = false;
}

void usb_poll(void)
{
	if (!usb_on) {
		return;
	}
	__asm volatile("cpsid i");
	bool idle = config != 0u && !streaming && !tx_busy;
	bool start = idle && want_dump && !con_usb_pending();
	if (idle && !start && con_usb_pending()) {
		con_tx_next();
	}
	__asm volatile("cpsie i");
	if (start) {
		dump_build();		// CRCs here, outside the interrupt (16 KB: a few ms)
		__asm volatile("cpsid i");
		want_dump = false;
		streaming = true;
		last_full = false;
		dump_state = 1;
		tx_busy = true;
		tx_next();
		__asm volatile("cpsie i");
	}
}

bool usb_dump_start(void)
{
	if (!usb_on || config == 0u || streaming || want_dump) {
		return false;
	}
	want_dump = true;
	return true;
}

// The PC sends a frame start every millisecond while the cable is in and it isn't asleep. Nothing else says the cable
// was pulled: the mic sees no bus reset, and config stays set until the next one. 500 ms without a new frame: gone
#define USB_GONE_MS	500u

bool usb_ready(void)
{
	static uint32_t moved_ms;
	static uint16_t last_fn = 0xFFFFu;
	if (!usb_on || config == 0u) {
		return false;
	}
	uint16_t fn = (uint16_t)(USB_FNR & 0x7FFu);
	if (fn != last_fn) {
		last_fn = fn;
		moved_ms = ms_now;
	}
	return ms_now - moved_ms < USB_GONE_MS;
}

bool usb_dump_busy(void)
{
	return want_dump || streaming;
}

void usb_dump_ack(const char *hex)
{
	char mine[9];
	snprintf(mine, sizeof mine, "%08lX", (unsigned long)boot_crc);
	bool same = dump_state >= 2u && strlen(hex) >= 8u;
	for (unsigned i = 0; same && i < 8u; i++) {
		char c = hex[i];
		if (c >= 'a' && c <= 'f') {
			c = (char)(c - 'a' + 'A');
		}
		same = c == mine[i];
	}
	if (dump_state >= 2u) {
		dump_state = same ? 3u : 4u;
	}
}

// The USB state, step by step, for the screen and the console: how far the PC got with the mic
static void usb_state_text(char *s, unsigned n)
{
	if (!usb_on) {
		snprintf(s, n, "USB off");
	} else if (n_resets == 0u) {
		snprintf(s, n, "USB on: no PC seen (CFG %lX, frame %lu)", (unsigned long)(USB_CFG & 0xFFu),
			 (unsigned long)(USB_FNR & 0x7FFu));
	} else if (addr_set == 0u) {
		snprintf(s, n, "USB: PC reset the bus x%u, no address", n_resets);
	} else if (config == 0u) {
		snprintf(s, n, "USB: address %u, not configured", addr_set);
	} else {
		snprintf(s, n, "USB connected: ready to dump");
	}
}

const char *usb_status(void)
{
	static char s[44];
	switch (dump_state) {
	case 1:
		snprintf(s, sizeof s, "USB: sending bootloader %lu%%", (unsigned long)(total ? sent * 100u / total : 0u));
		break;
	case 2:
		snprintf(s, sizeof s, "Bootloader sent, CRC %08lX", (unsigned long)boot_crc);
		break;
	case 3:
		snprintf(s, sizeof s, "Bootloader saved, CRC %08lX", (unsigned long)boot_crc);
		break;
	case 4:
		snprintf(s, sizeof s, "Save failed: CRC differs");
		break;
	default:
		usb_state_text(s, sizeof s);
		break;
	}
	return s;
}

// The home screen shows the USB line only once a PC is involved (bus reset seen) or a dump result is there
bool usb_status_home(void)
{
	return usb_on && (n_resets != 0u || dump_state != 0u);
}

// For the console log: a number that changes at each USB step
unsigned usb_stage(void)
{
	return !usb_on ? 0u : n_resets == 0u ? 1u : addr_set == 0u ? 2u : config == 0u ? 3u : 4u;
}

bool usb_status_good(void)
{
	return dump_state == 3u;
}
