// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT3288's SPI host link (docs/spec/modem-sct.md 1): sct_host_t's write and read over a board's SPI master
// (spi_bus_t: chip select and byte transfers, SPI mode 0) and the chip's data-waiting line (GPIO2, HOBIB). The board
// gives the bus, the line and the reset; this file holds the byte-level rules every board with the chip on SPI shares.
//
// - A write: chip select low, the packet's bytes, chip select high.
// - A read: while the data-waiting line is high, chip select low and whole 16-bit words clocked in, two bytes each. The
//   bytes clocked out meanwhile repeat the last byte written. Chip select stays low across reads until the line falls,
//   so a packet longer than one read's buffer is read under one select.
// - A framed read (packet_waiting given and framed set, once the chip's application runs on a radio wired so): the
//   packet line (GPIO 7) is high while the chip has packets queued and the data-waiting line marks each byte. Chip
//   select stays low while the packet line is high. A packet's sync and LEN are read a byte at a time, each once the
//   data-waiting line is high (a line low for SCT_SPI_BYTE_WAITS pauses in a row ends the read with the packet still
//   selected); the chip has the whole packet queued by then, so the rest (TYPE, the body and the pad byte that makes
//   the count even) comes in one transfer, which the board's bus may move by DMA.
// - The board's bus (spi_bus_t.xfer) moves the bytes however its MCU can: DMA where the MCU has it on that controller
//   (the caller sleeps meanwhile), a CPU loop, or bit-banged pins. Every way must keep bytes at least SCT_SPI_BYTE_NS
//   apart, start to start: a master with an inter-frame gap (set at its start), or a CPU loop no faster than that. A
//   DMA engine that clocks bytes back to back can't serve the chip.
#ifndef SCT_SPI_H
#define SCT_SPI_H

#include <stdint.h>
#include <stdbool.h>
#include "bus/spi_bus.h"
#include "sct_pkt.h"

typedef struct {
	const spi_bus_t *bus;
	bool (*data_waiting)(void);	// the line's level: true = the chip has data
	bool (*packet_waiting)(void);	// optional: the packet line's level (framed reads)
	void (*pause)(void);		// with packet_waiting: about 100 us
	// The link's state, zero at start
	uint8_t fill;			// the last byte written, clocked out while reading
	bool selected;			// a read left chip select low: the chip had more
	bool framed;			// reads are framed by the packet line (set by the board)
	uint8_t hdr_n;			// framed: sync and LEN bytes of the packet being read so far
	uint8_t len_hi;			// framed: its LEN's high byte
	uint16_t left;			// framed: bytes of its body still to read
	bool odd;			// an odd number of bytes clocked under the present select
	uint32_t evened;		// selects ended with one byte more to keep their count even
	uint8_t stash[SCT_PKT_MAX];	// framed: what the chip had ready as a write began, for the next read
	uint16_t stash_n, stash_at;
	uint32_t stashed;		// writes that read the chip's waiting packet first
} sct_spi_t;

#define SCT_SPI_BYTE_WAITS	200u
// The shortest time from one byte's start to the next's. The chip refills its send FIFO a few words per interrupt;
// bytes that come faster outrun it, and a stale byte is clocked out in place of the next (the rest of the packet one
// byte late). The limit is the byte rate, not the idle time: measured on the chip, slips at 6.5 us and less (2 MHz
// with a 2.5 us gap, 4 MHz with up to 3.75 us), none at 7 us and more. A faster clock gains nothing; a board takes
// the gap from its clock: SCT_SPI_BYTE_NS less the byte's 8 clocks
#define SCT_SPI_BYTE_NS		7500u
// The inter-byte gap in clocks of a bus at hz (none at SCT_SPI_GAPLESS_HZ and below)
#define SCT_SPI_GAP_CLOCKS(hz)	((uint32_t)(((uint64_t)SCT_SPI_BYTE_NS * (hz) + 999999999u) / 1000000000u) > 8u ? \
				 (uint32_t)(((uint64_t)SCT_SPI_BYTE_NS * (hz) + 999999999u) / 1000000000u) - 8u : 0u)
// The fastest clock whose byte alone takes SCT_SPI_BYTE_NS: a controller that can't pace bytes itself runs here and
// moves blocks by DMA with no gap
#define SCT_SPI_GAPLESS_HZ	(8000000000u / SCT_SPI_BYTE_NS)

// sct_host_t.write and .read, ctx an sct_spi_t
// sct_host_t.realign: one fill byte under its own select
void sct_spi_realign(void *ctx);
bool sct_spi_write(const uint8_t *buf, uint16_t len, void *ctx);
uint16_t sct_spi_read(uint8_t *buf, uint16_t max, void *ctx);
// sct_host_t.read_bulk, ctx an sct_spi_t: a framed read of n bytes in one transfer, without the data-waiting line's mark per byte, for a caller that knows
// how many the chip has queued (the replies to its own request): all of them are queued before the packet line
// rises, and with bytes SCT_SPI_BYTE_NS apart the chip keeps up. n is even: the chip's link moves 16-bit words,
// and an odd count leaves every later packet a byte out of step (the chip then answers each with one refusal). 0 when
// n is odd, the packet line is down (nothing read) or the transfer failed. The bytes go through the same packet reassembly as sct_spi_read's
uint16_t sct_spi_read_bulk(uint8_t *buf, uint16_t n, void *ctx);
// Chip select high and the state cleared: before the chip's reset
void sct_spi_reset(sct_spi_t *l);

#endif
