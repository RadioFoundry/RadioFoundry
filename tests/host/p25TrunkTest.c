// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive-only P25 trunking follower (core/p25/p25_follow.c) and the signaling it reads (core/p25/p25_tsbk.c):
// message layouts from bytes set by hand, the CRC and the trellis under bit errors, channel arithmetic, the follower's
// states on blocks fed by hand, random input, and whole systems on the air: control channels and voice channels
// modulated as C4FM into a discriminator tap with noise, through the soft modem, the framer and the P25 engine, with
// the receiver retuned wherever the follower asks.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fec/crc16.h"
#include "p25/p25_engine.h"
#include "p25/p25_follow.h"
#include "air/air_softmodem.h"
#include "air/air_syms.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0x5EED25;
static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static double gauss(void)
{
	double u = (rng() % 1000000 + 1) / 1000001.0, v = (rng() % 1000000) / 1000000.0;

	return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

// Bits into a block by hand, first bit of octet 0 is bit 0 (independent of the code under test)
static void put(uint8_t *b, unsigned at, unsigned n, uint32_t v)
{
	for (unsigned i = 0; i < n; i++) {
		unsigned k = at + i;
		uint8_t m = (uint8_t)(0x80 >> (k & 7));

		if ((v >> (n - 1 - i)) & 1)
			b[k / 8] |= m;
		else
			b[k / 8] &= (uint8_t)~m;
	}
}

// The packet CRC by the formula of TIA-102.BAAA-A 6.3.3, x^32 M(x) mod GM(x) inverted, bit by bit
static uint32_t pkt_crc_hand(const uint8_t *b, unsigned n)
{
	uint64_t r = 0;

	for (unsigned i = 0; i < n * 8 + 32; i++) {
		r = r << 1 | (i < n * 8 ? (b[i / 8] >> (7 - i % 8)) & 1u : 0u);
		if (r >> 32)
			r ^= 0x104C11DB7ull;
	}
	return (uint32_t)r ^ 0xFFFFFFFFu;
}

static void blk_hand(uint8_t b[P25_TSBK_BYTES], uint8_t op0, uint8_t mfid)
{
	memset(b, 0, P25_TSBK_BYTES);
	b[0] = op0;
	b[1] = mfid;
}

// ── Message layouts ──
static void testLayouts(void)
{
	uint8_t b[P25_TSBK_BYTES], c[P25_TSBK_BYTES];
	p25_tsbk_t m;

	// Group voice channel grant: service options, channel, group, source
	blk_hand(b, 0x80 | P25_OP_GRP_V_GRANT, 0x00);
	b[2] = 0xC3;
	b[3] = 0x12; b[4] = 0x34;
	b[5] = 0x0B; b[6] = 0xCD;
	b[7] = 0x12; b[8] = 0x34; b[9] = 0x56;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_GRANT && m.last && !m.prot && !m.u.grant.unit && m.u.grant.has_svc &&
	      m.u.grant.svc == 0xC3 && m.u.grant.ch == 0x1234 && m.u.grant.tg == 0x0BCD && m.u.grant.src == 0x123456,
	      "group grant: ch %04x tg %04x src %06x", m.u.grant.ch, m.u.grant.tg, m.u.grant.src);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "group grant made back");

	// Group voice channel grant update: two channel / group pairs
	blk_hand(b, P25_OP_GRP_V_UPDT, 0x00);
	b[2] = 0x10; b[3] = 0x05; b[4] = 0x00; b[5] = 0x64;
	b[6] = 0x20; b[7] = 0x07; b[8] = 0x00; b[9] = 0xC8;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_GRANT && !m.last && !m.u.grant.has_svc && m.u.grant.ch == 0x1005 &&
	      m.u.grant.tg == 100 && m.u.grant.ch2 == 0x2007 && m.u.grant.tg2 == 200, "update: %04x/%u %04x/%u",
	      m.u.grant.ch, m.u.grant.tg, m.u.grant.ch2, m.u.grant.tg2);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "update made back");

	// The explicit form: service options, a reserved octet, channel (T), channel (R), group. The listener tunes to T
	blk_hand(b, P25_OP_GRP_V_UPDT_EXP, 0x00);
	b[2] = 0x40;
	b[4] = 0x30; b[5] = 0x11;
	b[6] = 0x31; b[7] = 0x22;
	b[8] = 0x01; b[9] = 0x2C;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_GRANT && m.u.grant.svc == 0x40 && m.u.grant.ch == 0x3011 &&
	      m.u.grant.tg == 300, "explicit update: ch %04x tg %u", m.u.grant.ch, m.u.grant.tg);

	// Unit to unit voice channel grant: channel, target, source
	blk_hand(b, P25_OP_UU_V_GRANT, 0x00);
	b[2] = 0x10; b[3] = 0x09;
	b[4] = 0x00; b[5] = 0x27; b[6] = 0x11;
	b[7] = 0x0F; b[8] = 0x42; b[9] = 0x40;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_GRANT && m.u.grant.unit && m.u.grant.ch == 0x1009 &&
	      m.u.grant.dst == 10001 && m.u.grant.src == 1000000, "unit grant: dst %u src %u", m.u.grant.dst, m.u.grant.src);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "unit grant made back");

	// Network status: LRA, WACN 20, system 12, channel, service class
	blk_hand(b, 0x80 | P25_OP_NET_STS_BCST, 0x00);
	b[2] = 0x01;
	put(b, 24, 20, 0xBEE00);
	put(b, 44, 12, 0x2F3);
	b[7] = 0x10; b[8] = 0x04;
	b[9] = 0x70;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_NET && m.u.net.lra == 1 && m.u.net.wacn == 0xBEE00 &&
	      m.u.net.sysid == 0x2F3 && m.u.net.ch == 0x1004 && m.u.net.ssc == 0x70, "net: wacn %05x sys %03x",
	      m.u.net.wacn, m.u.net.sysid);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "net made back");

	// RFSS status: LRA, 4 flag bits, system, RFSS, site, channel, service class; the adjacent site's the same
	blk_hand(b, P25_OP_RFSS_STS_BCST, 0x00);
	b[2] = 0x01;
	put(b, 24, 4, 0x1);
	put(b, 28, 12, 0x2F3);
	b[5] = 0x02; b[6] = 0x05;
	b[7] = 0x10; b[8] = 0x04;
	b[9] = 0x70;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_RFSS && m.u.site.flags == 1 && m.u.site.sysid == 0x2F3 &&
	      m.u.site.rfss == 2 && m.u.site.site == 5 && m.u.site.ch == 0x1004, "rfss: sys %03x rfss %u site %u",
	      m.u.site.sysid, m.u.site.rfss, m.u.site.site);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "rfss made back");
	b[0] = P25_OP_ADJ_STS_BCST;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_ADJ && m.u.site.site == 5, "adjacent site");

	// Identifier update (the 800 MHz form): id 4, bandwidth 9, transmit offset sign + 8, spacing 10, base 32.
	// 851.00625 MHz, 6.25 kHz steps, 12.5 kHz wide, mobiles transmit 45 MHz below
	blk_hand(b, P25_OP_IDEN_UP, 0x00);
	put(b, 16, 4, 1);
	put(b, 20, 9, 100);
	put(b, 29, 1, 0);
	put(b, 30, 8, 180);
	put(b, 38, 10, 50);
	put(b, 48, 32, 851006250 / 5);
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_IDEN && m.u.iden.id == 1 && m.u.iden.bw_khz8 == 100 &&
	      m.u.iden.tx_off == -180 && m.u.iden.spacing == 50 && m.u.iden.base == 851006250 / 5 && !m.u.iden.tdma &&
	      m.u.iden.slots == 1, "iden: id %u bw %u off %d sp %u base %u", m.u.iden.id, m.u.iden.bw_khz8,
	      m.u.iden.tx_off, m.u.iden.spacing, m.u.iden.base);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "iden made back");

	// The TDMA form: id 4, channel type 4, offset sign + 13, spacing 10, base 32. Type 3 is two slots: not playable
	blk_hand(b, P25_OP_IDEN_UP_TDMA, 0x00);
	put(b, 16, 4, 2);
	put(b, 20, 4, 3);
	put(b, 24, 1, 1);
	put(b, 25, 13, 120);
	put(b, 38, 10, 100);
	put(b, 48, 32, 769006250 / 5);
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_IDEN && m.u.iden.id == 2 && m.u.iden.tdma && m.u.iden.slots == 2 &&
	      m.u.iden.type == 3 && m.u.iden.tx_off == 120 && m.u.iden.spacing == 100, "tdma iden: slots %u type %u off %d",
	      m.u.iden.slots, m.u.iden.type, m.u.iden.tx_off);
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "tdma iden made back");
	put(b, 20, 4, 1);	// type 1: single slot, full rate (FDMA)
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && !m.u.iden.tdma && m.u.iden.slots == 1, "tdma form, FDMA type");

	// The VHF/UHF form: bandwidth code 4 is 6.25 kHz, 5 is 12.5 kHz
	blk_hand(b, P25_OP_IDEN_UP_VU, 0x00);
	put(b, 16, 4, 3);
	put(b, 20, 4, 5);
	put(b, 38, 10, 100);
	put(b, 48, 32, 136000000 / 5);
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_IDEN && m.u.iden.bw_khz8 == 100 && m.u.iden.base == 136000000 / 5,
	      "vu iden: bw %u", m.u.iden.bw_khz8);

	// Secondary control channels, system services
	blk_hand(b, P25_OP_SCCB, 0x00);
	b[2] = 1; b[3] = 3;
	b[4] = 0x10; b[5] = 0x06; b[6] = 0x70;
	b[7] = 0x10; b[8] = 0x07; b[9] = 0x70;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_SCCB && m.u.sccb.ch[0] == 0x1006 && m.u.sccb.ch[1] == 0x1007,
	      "sccb");
	p25_tsbk_make(&m, c);
	CHECK(!memcmp(b, c, P25_TSBK_BYTES), "sccb made back");
	blk_hand(b, P25_OP_SYS_SRV_BCST, 0x00);
	put(b, 24, 24, 0xABCDEF);
	put(b, 48, 24, 0x123456);
	b[9] = 7;
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_SYS_SRV && m.u.svc.avail == 0xABCDEF && m.u.svc.supp == 0x123456 &&
	      m.u.svc.prio == 7, "system services");

	// Not decoded: a manufacturer's own block (even with a grant's opcode), a protected one, another opcode
	blk_hand(b, P25_OP_GRP_V_GRANT, 0x90);
	p25_tsbk_seal(b);
	CHECK(!p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_MFR && m.mfid == 0x90, "manufacturer's block");
	blk_hand(b, P25_TSBK_P | P25_OP_GRP_V_GRANT, 0x00);
	p25_tsbk_seal(b);
	CHECK(!p25_tsbk_parse(b, &m) && m.prot, "protected block");
	blk_hand(b, 0x31, 0x00);
	p25_tsbk_seal(b);
	CHECK(!p25_tsbk_parse(b, &m) && m.kind == P25_TSBK_OTHER && m.opcode == 0x31, "another opcode");

	// The header of a multi-block trunking packet
	{
		p25_mbt_t h = { .format = P25_PDU_FMT_AMBTC, .sap = 61, .mfid = 0, .blocks = 2, .opcode = 0x3C }, g;

		p25_mbt_make(&h, b);
		CHECK(p25_mbt_parse(b, &g) && g.format == h.format && g.sap == 61 && g.blocks == 2 && g.opcode == 0x3C &&
		      fec_crc_ok(b, 10, 0), "MBT header");
		h.sap = 0;	// a packet of another service
		p25_mbt_make(&h, b);
		CHECK(!p25_mbt_parse(b, &g), "not a trunking packet");
	}

	// The network status broadcast, extended format (TIA-102.AABC-D 6.2.11.2): LRA and system in the header, WACN,
	// channel (T), channel (R) and service class in the one data block, which ends in the packet CRC
	{
		uint8_t d[P25_TSBK_BYTES], h2[P25_TSBK_BYTES], d2[P25_TSBK_BYTES];
		uint32_t crc;

		memset(b, 0, sizeof b);
		b[0] = 0x20 | P25_PDU_FMT_AMBTC;	// outbound
		b[1] = 0xC0 | 61;
		b[3] = 0x05;				// LRA
		b[4] = 0x02; b[5] = 0xF3;		// system
		b[6] = 0x80 | 1;
		b[7] = P25_OP_NET_STS_BCST;
		p25_tsbk_seal(b);
		memset(d, 0, sizeof d);
		put(d, 0, 20, 0x92A3D);
		d[3] = 0x10; d[4] = 0x04;		// channel (T)
		d[5] = 0x18; d[6] = 0x04;		// channel (R)
		d[7] = 0x70;
		crc = pkt_crc_hand(d, 8);
		d[8] = (uint8_t)(crc >> 24); d[9] = (uint8_t)(crc >> 16); d[10] = (uint8_t)(crc >> 8); d[11] = (uint8_t)crc;
		CHECK(p25_packet_crc(d, 8) == crc, "packet CRC: %08x, by hand %08x", p25_packet_crc(d, 8), crc);
		CHECK(p25_mbt_net_parse(b, d, &m) && m.kind == P25_TSBK_NET && m.u.net.lra == 5 && m.u.net.wacn == 0x92A3D &&
		      m.u.net.sysid == 0x2F3 && m.u.net.ch == 0x1004 && m.u.net.ssc == 0x70,
		      "extended net: wacn %05x sys %03x ch %04x", m.u.net.wacn, m.u.net.sysid, m.u.net.ch);
		{
			p25_tsbk_t back;

			p25_mbt_net_make(&m, h2, d2);	// (channel (R) not kept: made back as 0)
			CHECK(!memcmp(b, h2, P25_TSBK_BYTES) && p25_mbt_net_parse(h2, d2, &back) && !memcmp(&back, &m, sizeof m),
			      "extended net made back");
		}
		d2[1] ^= 0x10;	// a bit wrong in the WACN: the packet CRC fails
		CHECK(!p25_mbt_net_parse(h2, d2, &m), "extended net: packet CRC failed");
		memcpy(d2, d, sizeof d2);
		h2[7] = P25_OP_ADJ_STS_BCST;
		p25_tsbk_seal(h2);
		CHECK(!p25_mbt_net_parse(h2, d2, &m), "another opcode: not a network status");
		memcpy(h2, b, sizeof h2);
		h2[2] = 0x90;	// another manufacturer's
		p25_tsbk_seal(h2);
		CHECK(!p25_mbt_net_parse(h2, d2, &m), "another manufacturer's: not a network status");
		memcpy(h2, b, sizeof h2);
		h2[6] = 0x80 | 2;
		p25_tsbk_seal(h2);
		CHECK(!p25_mbt_net_parse(h2, d2, &m), "two data blocks: not this layout");
	}
}

// ── The CRC, the blocks in a unit, the trellis ──
static void testBlocks(void)
{
	uint8_t b[P25_TSBK_BYTES], got[P25_TSBK_BYTES], unit[P25_UNIT_BYTES_MAX], blks[3][P25_TSBK_BYTES];
	unsigned missed = 0, wrong = 0, fixed[7] = { 0 }, tries = 0;

	// Every single bit error and every burst of up to 16 is seen
	for (unsigned i = 0; i < 10; i++)
		b[i] = (uint8_t)rng();
	p25_tsbk_seal(b);
	CHECK(fec_crc_ok(b, 10, 0), "sealed");
	for (unsigned k = 0; k < 96; k++) {
		for (unsigned len = 1; len <= 16 && k + len <= 96; len++) {
			memcpy(got, b, sizeof(got));
			for (unsigned j = 0; j < len; j++)
				if (j == 0 || j == len - 1 || (rng() & 1))
					got[(k + j) / 8] ^= (uint8_t)(0x80 >> ((k + j) & 7));
			if (fec_crc_ok(got, 10, 0))
				missed++;
		}
	}
	CHECK(missed == 0, "CRC: %u bursts missed", missed);

	CHECK(p25_blocks_syms(1) == 180 && p25_blocks_syms(2) == 288 && p25_blocks_syms(3) == 360 &&
	      p25_blocks_syms(P25_PDU_BLOCKS_MAX) == P25_UNIT_SYMS_MAX, "unit lengths %u %u %u", p25_blocks_syms(1),
	      p25_blocks_syms(2), p25_blocks_syms(3));
	CHECK(p25_block_end_sym(0) == 158 && p25_block_end_sym(1) == 259 && p25_block_end_sym(2) == 359, "block ends");

	// Three blocks in a TSDU, each back clean, then with dibits in error spread over each block
	p25_unit_begin(unit, p25_blocks_syms(3), 0x293, P25_DUID_TSDU, P25_SS_IDLE);
	for (unsigned k = 0; k < 3; k++) {
		for (unsigned i = 0; i < 10; i++)
			blks[k][i] = (uint8_t)rng();
		blks[k][0] = (uint8_t)((k == 2 ? P25_TSBK_LB : 0) | (blks[k][0] & 0x3F));
		p25_tsbk_seal(blks[k]);
		p25_block_put(unit, (uint8_t)k, blks[k]);
	}
	{
		uint16_t nac;
		uint8_t duid;

		CHECK(p25_nid_get(unit, &nac, &duid) == 0 && nac == 0x293 && duid == P25_DUID_TSDU, "TSDU NID");
	}
	for (unsigned k = 0; k < 3; k++)
		CHECK(p25_block_get(unit, (uint8_t)k, got) == 0 && !memcmp(got, blks[k], P25_TSBK_BYTES), "block %u clean", k);
	for (unsigned errs = 1; errs <= 6; errs++) {
		for (unsigned t = 0; t < 40; t++) {
			uint8_t u2[P25_UNIT_BYTES_MAX];
			unsigned k = t % 3;
			int r;

			memcpy(u2, unit, sizeof(u2));
			// errs dibits in error, one in every 98 / errs of the block's
			for (unsigned e = 0; e < errs; e++) {
				uint16_t at = (uint16_t)(112 + k * 196 + 2 * (e * (98 / errs) + rng() % (98 / errs)));

				p25_bits_put(u2, at, 2, (p25_bits_get(u2, at, 2) + 1 + rng() % 3) & 3);
			}
			r = p25_block_get(u2, (uint8_t)k, got);
			if (r >= 0 && !memcmp(got, blks[k], P25_TSBK_BYTES))
				fixed[errs]++;
			else if (r >= 0)
				wrong++;	// decoded to another block whose CRC held
		}
	}
	tries = 40;
	printf("  trellis, blocks of %u corrected with 1..6 dibits in error: %u %u %u %u %u %u\n", tries, fixed[1], fixed[2],
	       fixed[3], fixed[4], fixed[5], fixed[6]);
	CHECK(fixed[1] == tries && fixed[2] >= tries * 9 / 10 && fixed[3] >= tries * 3 / 4 && wrong == 0,
	      "trellis: %u %u %u of %u corrected, %u wrong", fixed[1], fixed[2], fixed[3], tries, wrong);
	// A block of noise: the CRC catches it
	for (unsigned i = 0; i < sizeof(unit); i++)
		unit[i] = (uint8_t)rng();
	missed = 0;
	for (unsigned t = 0; t < 2000; t++) {
		for (unsigned i = 14; i < 14 + 25; i++)
			unit[i] = (uint8_t)rng();
		if (p25_block_get(unit, 0, got) >= 0)
			missed++;
	}
	CHECK(missed <= 1, "noise blocks passing the CRC: %u of 2000", missed);
}

// ── Channel numbers to frequencies ──
static void testChannels(void)
{
	// 851.00625 MHz, 6.25 kHz steps
	CHECK(p25_chan_hz(0x1000, 851006250, 1250, 1) == 851006250, "channel 0");
	CHECK(p25_chan_hz(0x1001, 851006250, 1250, 1) == 851012500, "channel 1");
	CHECK(p25_chan_hz(0x1FFF, 851006250, 1250, 1) == 876600000, "channel 4095: %u", p25_chan_hz(0x1FFF, 851006250, 1250, 1));
	// 136 MHz, 2.5 kHz steps (20 x 125 Hz on air)
	CHECK(p25_chan_hz(0x0010, 136000000, 500, 1) == 136040000, "VHF channel 16");
	// Two slots per carrier, 12.5 kHz: channels 6 and 7 are both on carrier 3
	CHECK(p25_chan_hz(0x2006, 769006250, 2500, 2) == 769043750 && p25_chan_hz(0x2007, 769006250, 2500, 2) == 769043750,
	      "TDMA carrier");
	// Past 32 bits, or no base: none
	CHECK(p25_chan_hz(0x0FFF, 0xFFFFFF00u, 1250, 1) == 0 && p25_chan_hz(0x0001, 0, 1250, 1) == 0, "out of range");
}

// ── The follower on blocks fed by hand ──
#define HZ_CC1		851031250u	// iden 1 channel 4
#define HZ_CC2		851050000u	// programmed only by frequency
#define HZ_VA		851068750u	// iden 1 channel 10
#define WACN		0xA4C21u
#define SYSID		0x2F3u
#define NAC		0x293u
#define OUR_UNIT	10001u

static struct { uint32_t hz; uint8_t what; uint32_t id; uint32_t at; } tunes[400];
static unsigned ntunes, nfallback;
static uint32_t now_ms;
static bool tune_pending;

static void h_tune(uint32_t hz, uint8_t what, uint32_t id, void *ctx)
{
	(void)ctx;
	if (ntunes < 400)
		tunes[ntunes++] = (typeof(tunes[0])){ hz, what, id, now_ms };
	tune_pending = true;
}
static void h_fallback(void *ctx) { (void)ctx; nfallback++; }
static const p25_follow_hooks_t fhooks = { .tune = h_tune, .fallback = h_fallback };

static void mk_net(uint8_t b[P25_TSBK_BYTES], uint32_t wacn, uint16_t sysid)
{
	p25_tsbk_t m = { .kind = P25_TSBK_NET, .last = true, .u.net = { .lra = 1, .wacn = wacn, .sysid = sysid, .ch = 0x1004 } };

	p25_tsbk_make(&m, b);
}
static void mk_rfss(uint8_t b[P25_TSBK_BYTES], uint8_t kind, uint16_t sysid, uint8_t site, uint16_t ch)
{
	p25_tsbk_t m = { .kind = kind, .u.site = { .lra = 1, .sysid = sysid, .rfss = 1, .site = site, .ch = ch, .ssc = 0x70 } };

	p25_tsbk_make(&m, b);
}
static void mk_iden(uint8_t b[P25_TSBK_BYTES], uint8_t form, uint8_t id, uint8_t type, uint32_t base_hz, uint16_t spacing)
{
	p25_tsbk_t m = { .kind = P25_TSBK_IDEN, .u.iden = { .id = id, .form = form, .type = type, .base = base_hz / 5,
				     .spacing = spacing, .tx_off = -180, .bw_khz8 = 100 } };

	p25_tsbk_make(&m, b);
}
static void mk_grant(uint8_t b[P25_TSBK_BYTES], uint8_t op, uint8_t svc, uint16_t ch, uint16_t tg, uint32_t src)
{
	p25_tsbk_t m = { .kind = P25_TSBK_GRANT, .opcode = op };

	m.u.grant.svc = svc;
	m.u.grant.ch = ch;
	if (op == P25_OP_UU_V_GRANT || op == P25_OP_UU_V_UPDT)
		m.u.grant.dst = tg;
	else
		m.u.grant.tg = tg;
	m.u.grant.src = src;
	p25_tsbk_make(&m, b);
}
static void mk_sccb(uint8_t b[P25_TSBK_BYTES], uint16_t ch)
{
	p25_tsbk_t m = { .kind = P25_TSBK_SCCB, .u.sccb = { .rfss = 1, .site = 3, .ch = { ch, 0 } } };

	p25_tsbk_make(&m, b);
}

static void retune(p25_follow_t *f)
{
	tune_pending = false;
	p25_follow_retuned(f, now_ms);
}
static void unit_duid(p25_follow_t *f, uint8_t duid)
{
	static uint8_t air[P25_UNIT_BYTES_MAX];
	p25_rx_unit_t u = { .duid = duid, .nac = NAC, .nsyms = P25_LDU_SYMS, .air = air };

	p25_follow_unit(f, &u, now_ms);
}
static void run_ms(p25_follow_t *f, uint32_t ms);
// A terminator with link control lcf (P25_LCF_RELEASE: the channel is released)
static void term_lc(p25_follow_t *f, uint8_t lcf)
{
	uint8_t air[P25_UNIT_BYTES_MAX], raw[P25_LC_BYTES] = { lcf };
	p25_rx_unit_t u = { .duid = P25_DUID_TDULC, .nac = NAC, .nsyms = P25_TDULC_SYMS, .air = air };

	memset(air, 0, sizeof(air));
	p25_unit_begin(air, P25_TDULC_SYMS, NAC, P25_DUID_TDULC, P25_SS_UNKNOWN);
	p25_tdulc_put(air, raw);
	p25_follow_unit(f, &u, now_ms);
}
// Voice, then the channel released: the call followed is over
static void call_done(p25_follow_t *f)
{
	run_ms(f, 10);
	unit_duid(f, P25_DUID_LDU1);
	term_lc(f, P25_LCF_RELEASE);
}
static bool cc_alive;	// the control channel keeps sending (a network status block every 200 ms)
static uint32_t cc_wacn = WACN;	// ... naming this WACN
static void run_ms(p25_follow_t *f, uint32_t ms)
{
	for (uint32_t end = now_ms + ms; now_ms < end;) {
		now_ms += 10;
		if (cc_alive && now_ms % 200 == 0 && f->view.state == P25_FOLLOW_CONTROL) {
			uint8_t b[P25_TSBK_BYTES];

			mk_net(b, cc_wacn, SYSID);
			p25_follow_tsbk(f, b, NAC, now_ms);
		}
		p25_follow_tick(f, now_ms);
		if (tune_pending)
			retune(f);
	}
}
static p25_follow_view_t view(const p25_follow_t *f)
{
	p25_follow_view_t v;

	p25_follow_view(f, &v);
	return v;
}

// ── Inbound signaling: the radio's blocks, and the answers to them ──
static void testInbound(void)
{
	static uint8_t unit[P25_UNIT_BYTES_MAX];
	p25_isp_t m = { .opcode = P25_ISP_GRP_V_REQ, .svc = 0x04, .tg = 0x1234, .src = 0xABCDEF }, g;
	uint8_t b[P25_TSBK_BYTES], c[P25_TSBK_BYTES];
	p25_tsbk_t r, q;
	uint16_t nac, n;
	uint8_t duid;

	// Layout by hand: a voice request is the outbound grant with the channel reserved
	p25_isp_make(&m, b);
	CHECK(b[0] == (P25_TSBK_LB | 0x00) && b[1] == 0 && b[2] == 0x04 && b[3] == 0 && b[4] == 0 && b[5] == 0x12 &&
	      b[6] == 0x34 && b[7] == 0xAB && b[8] == 0xCD && b[9] == 0xEF && fec_crc_ok(b, 10, 0),
	      "voice request layout");
	CHECK(p25_isp_parse(b, &g) && g.known && g.svc == 0x04 && g.tg == 0x1234 && g.src == 0xABCDEF, "voice request back");
	// Layout by hand: 12 reserved bits, system, group, unit ID. A control channel read the group and unit ID one octet
	// early when they were packed at bits 16 and 32.
	m = (p25_isp_t){ .opcode = P25_ISP_GRP_AFF_REQ, .sysid = 0x13B, .tg = 0x01F9, .src = 0x00235C };
	p25_isp_make(&m, b);
	CHECK(b[0] == (P25_TSBK_LB | 0x28) && b[1] == 0 && b[2] == 0x00 && b[3] == 0x01 && b[4] == 0x3B && b[5] == 0x01 &&
	      b[6] == 0xF9 && b[7] == 0x00 && b[8] == 0x23 && b[9] == 0x5C && fec_crc_ok(b, 10, 0),
	      "affiliation request layout");
	m = (p25_isp_t){ .opcode = P25_ISP_GRP_AFF_REQ, .sysid = SYSID, .tg = 201, .src = OUR_UNIT };
	p25_isp_make(&m, b);
	CHECK(p25_isp_parse(b, &g) && g.sysid == SYSID && g.tg == 201 && g.src == OUR_UNIT, "affiliation request");
	m = (p25_isp_t){ .opcode = P25_ISP_U_REG_REQ, .wacn = WACN, .sysid = SYSID, .src = OUR_UNIT };
	p25_isp_make(&m, b);
	CHECK(p25_isp_parse(b, &g) && g.wacn == WACN && g.sysid == SYSID && g.src == OUR_UNIT && g.opcode == 0x2C,
	      "registration request");
	b[1] = 0x90;
	p25_tsbk_seal(b);
	CHECK(!p25_isp_parse(b, &g) && g.mfid == 0x90, "inbound manufacturer's block not taken");

	// The unit: a one-block TSDU, status symbols "unknown"; through the receive side's decoder, clean and with errors
	p25_isp_make(&m, b);
	n = p25_isp_unit(unit, NAC, b);
	CHECK(n == p25_blocks_syms(1) && n == 180, "inbound unit length %u", n);
	CHECK(p25_nid_get(unit, &nac, &duid) == 0 && nac == NAC && duid == P25_DUID_TSDU, "inbound NID");
	CHECK(p25_status_get(unit, 0) == P25_SS_UNKNOWN && p25_status_get(unit, 4) == P25_SS_UNKNOWN, "inbound status symbols");
	CHECK(p25_block_get(unit, 0, c) == 0 && memcmp(b, c, P25_TSBK_BYTES) == 0, "inbound block round trip");
	for (unsigned k = 0; k < 4; k++)
		p25_bits_put(unit, (uint16_t)(112 + 30 + 40 * k), 1, p25_bits_get(unit, (uint16_t)(112 + 30 + 40 * k), 1) ^ 1);
	CHECK(p25_block_get(unit, 0, c) > 0 && memcmp(b, c, P25_TSBK_BYTES) == 0, "inbound block with 4 bit errors");
	CHECK(p25_isp_parse(c, &g) && g.src == OUR_UNIT, "inbound block parsed after the errors");

	// The answers
	r = (p25_tsbk_t){ .kind = P25_TSBK_REG_RSP, .last = true, .u.reg = { .rv = P25_RV_DENY, .sysid = SYSID, .id = OUR_UNIT, .addr = 0x123456 } };
	p25_tsbk_make(&r, b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_REG_RSP && q.opcode == 0x2C && q.u.reg.rv == P25_RV_DENY &&
	      q.u.reg.sysid == SYSID && q.u.reg.id == OUR_UNIT && q.u.reg.addr == 0x123456, "registration response");
	r = (p25_tsbk_t){ .kind = P25_TSBK_AFF_RSP, .u.aff = { .global = true, .gav = P25_RV_ACCEPT, .ann = 77, .tg = 201, .dst = OUR_UNIT } };
	p25_tsbk_make(&r, b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_AFF_RSP && q.opcode == 0x28 && q.u.aff.global && q.u.aff.gav == 0 &&
	      q.u.aff.ann == 77 && q.u.aff.tg == 201 && q.u.aff.dst == OUR_UNIT, "affiliation response");
	r = (p25_tsbk_t){ .kind = P25_TSBK_DENY, .u.rsp = { .aiv = true, .svc = P25_ISP_GRP_V_REQ, .reason = 0x59, .info = 201, .dst = OUR_UNIT } };
	p25_tsbk_make(&r, b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_DENY && q.opcode == 0x27 && q.u.rsp.aiv && q.u.rsp.svc == 0 &&
	      q.u.rsp.reason == 0x59 && q.u.rsp.info == 201 && q.u.rsp.dst == OUR_UNIT, "deny response");
	CHECK(b[2] == 0x80 && b[3] == 0x59 && b[7] == (uint8_t)(OUR_UNIT >> 16), "deny response layout");
	r.kind = P25_TSBK_QUEUED;
	p25_tsbk_make(&r, b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_QUEUED && q.opcode == 0x21 && q.u.rsp.reason == 0x59, "queued response");
}

// Extended functions (TIA-102.AABC-D 2.3.15, 6.2.6, 6.1.7, 6.2.1): the command, its acknowledgment by the unit and the
// FNE's acknowledgment of that, laid out by hand; the extended (multi-block) command normalized to the abbreviated one
static void testExtFunction(void)
{
	static uint8_t unit[P25_UNIT_BYTES_MAX];
	uint8_t b[P25_TSBK_BYTES], c[P25_TSBK_BYTES], hdr[P25_TSBK_BYTES], data[P25_TSBK_BYTES];
	p25_tsbk_t q, r;
	p25_isp_t m, g;
	uint32_t crc;

	// The command: class, operand, arguments (the source), target. Radio Inhibit from the FNE's dispatch address
	blk_hand(b, P25_TSBK_LB | 0x24, 0);
	put(b, 16, 8, P25_XFN_CLASS_UNIT);
	put(b, 24, 8, P25_XFN_INHIBIT);
	put(b, 32, 24, P25_WUID_FNE_DISPATCH);
	put(b, 56, 24, OUR_UNIT);
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_EXT_FNCT && q.opcode == 0x24 && q.u.xfn.cls == 0 &&
	      q.u.xfn.op == 0x7F && q.u.xfn.arg == 0xFFFFFC && q.u.xfn.dst == OUR_UNIT, "extended function command");
	p25_tsbk_make(&q, c);
	CHECK(memcmp(b, c, P25_TSBK_BYTES) == 0, "extended function command made back");
	r = (p25_tsbk_t){ .kind = P25_TSBK_EXT_FNCT, .last = true,
			  .u.xfn = { .cls = 0, .op = P25_XFN_UNINHIBIT, .arg = 0x000123, .dst = 0xABCDEF } };
	p25_tsbk_make(&r, c);
	CHECK(c[0] == 0xA4 && c[2] == 0 && c[3] == 0x7E && c[4] == 0 && c[5] == 0x01 && c[6] == 0x23 && c[7] == 0xAB &&
	      c[9] == 0xEF, "radio uninhibit layout");
	CHECK(P25_XFN_CHECK == 0x00 && P25_XFN_DETACH == 0x7D && P25_XFN_ACK == 0x80, "extended function operands");

	// The FNE's acknowledgment: AIV, EX, the service answered (6 bits), additional information (octets 3-6), target
	blk_hand(b, P25_TSBK_LB | 0x20, 0);
	put(b, 16, 1, 1);
	put(b, 18, 6, 0x24);
	put(b, 24, 32, P25_WUID_SYSTEM);
	put(b, 56, 24, OUR_UNIT);
	p25_tsbk_seal(b);
	CHECK(p25_tsbk_parse(b, &q) && q.kind == P25_TSBK_ACK_FNE && q.opcode == 0x20 && q.u.rsp.aiv && !q.u.rsp.ex &&
	      q.u.rsp.svc == 0x24 && q.u.rsp.info == 0xFFFFFD && q.u.rsp.dst == OUR_UNIT, "FNE acknowledgment");
	p25_tsbk_make(&q, c);
	CHECK(memcmp(b, c, P25_TSBK_BYTES) == 0, "FNE acknowledgment made back");

	// The unit's response: the command's class, operand with the ACK bit, the requester as argument; our ID as source
	m = (p25_isp_t){ .opcode = P25_ISP_EXT_FNCT_RSP, .xcls = 0, .xop = P25_XFN_INHIBIT | P25_XFN_ACK,
			 .xarg = P25_WUID_FNE_DISPATCH, .src = OUR_UNIT };
	p25_isp_make(&m, b);
	CHECK(b[0] == (P25_TSBK_LB | 0x24) && b[1] == 0 && b[2] == 0 && b[3] == 0xFF && b[4] == 0xFF && b[5] == 0xFF &&
	      b[6] == 0xFC && b[7] == (uint8_t)(OUR_UNIT >> 16) && b[8] == (uint8_t)(OUR_UNIT >> 8) &&
	      b[9] == (uint8_t)OUR_UNIT && fec_crc_ok(b, 10, 0), "extended function response layout");
	CHECK(p25_isp_parse(b, &g) && g.known && g.xcls == 0 && g.xop == 0xFF && g.xarg == 0xFFFFFC && g.src == OUR_UNIT,
	      "extended function response back");

	// The extended format: target in the header, the source's WACN and system around the header and data block, the
	// extended function in data octets 2-6, the packet CRC last
	memset(hdr, 0, sizeof hdr);
	hdr[0] = 0x37;
	hdr[1] = 0xFD;
	hdr[3] = (uint8_t)(OUR_UNIT >> 16);
	hdr[4] = (uint8_t)(OUR_UNIT >> 8);
	hdr[5] = (uint8_t)OUR_UNIT;
	hdr[6] = 0x81;
	hdr[7] = 0x24;
	hdr[8] = 0xBE;
	hdr[9] = 0xE0;
	p25_tsbk_seal(hdr);
	memset(data, 0, sizeof data);
	data[0] = 0x12;
	data[1] = 0x34;
	data[2] = P25_XFN_CLASS_UNIT;
	data[3] = P25_XFN_INHIBIT;
	data[4] = 0xFF;
	data[5] = 0xFF;
	data[6] = 0xFC;
	crc = pkt_crc_hand(data, 8);
	data[8] = (uint8_t)(crc >> 24);
	data[9] = (uint8_t)(crc >> 16);
	data[10] = (uint8_t)(crc >> 8);
	data[11] = (uint8_t)crc;
	{
		p25_rx_unit_t u = { .duid = P25_DUID_PDU, .nac = NAC, .nsyms = p25_blocks_syms(2), .air = unit };

		p25_unit_begin(unit, u.nsyms, u.nac, u.duid, P25_SS_UNKNOWN);
		p25_block_put(unit, 0, hdr);
		p25_block_put(unit, 1, data);
		CHECK(p25_mbt_status(&u, c) && p25_tsbk_parse(c, &q) && q.kind == P25_TSBK_EXT_FNCT && q.u.xfn.cls == 0 &&
		      q.u.xfn.op == 0x7F && q.u.xfn.arg == 0xFFFFFC && q.u.xfn.dst == OUR_UNIT, "extended format command");
		data[4] ^= 1;
		p25_block_put(unit, 1, data);
		CHECK(!p25_mbt_status(&u, c), "extended format command, bad packet CRC");
	}
}

// Phase 2 (cfg.phase2): a two-slot channel's grant is followed on its carrier with view.slot set; the slot's events
// keep the call, end it, or skip it encrypted
static void testFollowPhase2(void)
{
#if CONFIG_P25_PHASE2
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .site = 3 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_SKIP_ENC, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ncc = 1, .cc = cc, .phase2 = true };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	ntunes = nfallback = 0;
	now_ms = 1000;
	cc_alive = false;
	p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
	retune(&f);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).slot == 0xFF, "phase 2: control channel held");
	cc_alive = true;
	// Identifier 2: two slots a carrier, 12.5 kHz. Channel 3 is the second carrier's slot 1
	mk_iden(b, P25_OP_IDEN_UP_TDMA, 2, 3, 769006250, 100);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	n = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x2003, 100, 4321);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_VOICE && v.slot == 1 && v.voice_hz == 769018750 && v.tg == 100 && v.tdma == 0 &&
	      v.refused == P25_REFUSE_NONE && ntunes == n + 1 && tunes[n].hz == 769018750 &&
	      tunes[n].what == P25_FOLLOW_TUNE_GROUP && tunes[n].id == 100, "phase 2: grant followed, slot %u hz %u",
	      v.slot, v.voice_hz);
	// Ignored until the receiver is there
	p25_follow_slot(&f, P25_FOLLOW_SLOT_END, 0, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "phase 2: events of the old channel ignored");
	retune(&f);
	// Voice keeps the call past the voice-lost time
	for (unsigned k = 0; k < 4; k++) {
		run_ms(&f, P25_FOLLOW_VOICE_LOST_MS / 2);
		p25_follow_slot(&f, P25_FOLLOW_SLOT_VOICE, 4321, now_ms);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).src == 4321, "phase 2: voice keeps the call");
	// An over's end keeps the slot for the reply, for as long as the slot says so and the hang time runs
	for (unsigned k = 0; k < 6; k++) {
		run_ms(&f, 200);
		p25_follow_slot(&f, P25_FOLLOW_SLOT_END, 0, now_ms);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 1, "phase 2: kept between overs");
	p25_follow_slot(&f, P25_FOLLOW_SLOT_VOICE, 4322, now_ms);
	CHECK(view(&f).src == 4322, "phase 2: the reply's talker");
	run_ms(&f, 10);
	// The slot free: back at once, slot cleared, and a new call's update is followed
	p25_follow_slot(&f, P25_FOLLOW_SLOT_FREE, 0, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.slot == 0xFF && ntunes == n + 2 && tunes[n + 1].hz == HZ_CC1,
	      "phase 2: the end brings it back");
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x2003, 100, 0);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 3, "phase 2: a new call right after is followed");
	retune(&f);
	// Free slots before the call's first voice do not end it; the hang time does, if none comes
	for (unsigned k = 0; k < 10; k++) {
		run_ms(&f, 200);
		p25_follow_slot(&f, P25_FOLLOW_SLOT_FREE, 0, now_ms);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "phase 2: waiting for the first voice");
	for (unsigned k = 0; k < 10; k++) {
		run_ms(&f, 200);
		p25_follow_slot(&f, P25_FOLLOW_SLOT_FREE, 0, now_ms);
	}
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 4, "phase 2: not for long");
	retune(&f);
	n += 2;
	// A slot event on the control channel does nothing
	p25_follow_slot(&f, P25_FOLLOW_SLOT_END, 0, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 2, "phase 2: no slot event off a voice channel");
	// Slot 0 of the same carrier; the call is encrypted: skipped, and its updates with it
	run_ms(&f, P25_FOLLOW_REJOIN_MS + 100);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x2002, 100, 77);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_VOICE && v.slot == 0 && v.voice_hz == 769018750 && ntunes == n + 3, "phase 2: slot 0");
	retune(&f);
	p25_follow_slot(&f, P25_FOLLOW_SLOT_ENC, 0, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.enc && v.enc_skip == 1 && v.refused == P25_REFUSE_ENC && ntunes == n + 4,
	      "phase 2: encrypted call skipped");
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x2002, 100, 0);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 4, "phase 2: its updates skipped");
	// A call that never gives voice (too weak, or not yet descrambled): the voice-lost time ends it
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x2000, 100, 78);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).slot == 0 && view(&f).voice_hz == 769006250, "phase 2: carrier 0");
	retune(&f);
	run_ms(&f, P25_FOLLOW_VOICE_LOST_MS + 100);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.voice_lost == 2 && v.slot == 0xFF, "phase 2: silent call ends");
	retune(&f);
	// The slot given to another group after our voice: held for the reply. Given away before it: stale, no hold
	cfg.hold_ms = 3000;
	for (unsigned k = 0; k < 2; k++) {
		run_ms(&f, P25_FOLLOW_REJOIN_MS + 100);
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x2000, 100, 80);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		retune(&f);
		run_ms(&f, 20);
		if (k == 0)
			p25_follow_slot(&f, P25_FOLLOW_SLOT_VOICE, 80, now_ms);
		run_ms(&f, 20);
		p25_follow_slot(&f, P25_FOLLOW_SLOT_WRONG, 0, now_ms);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && f.hold_tg == (k == 0 ? 100 : 0),
		      "phase 2: slot given away %s our voice: hold %u", k == 0 ? "after" : "before", f.hold_tg);
		retune(&f);
		f.hold_tg = 0;
	}
	cfg.hold_ms = 0;
	// A four-slot carrier (identifier 4, channel type 4) is not Phase 2's: refused as TDMA
	run_ms(&f, P25_FOLLOW_REJOIN_MS + 100);
	mk_iden(b, P25_OP_IDEN_UP_TDMA, 4, 4, 770006250, 100);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	n = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x4006, 100, 79);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.tdma == 1 && v.refused == P25_REFUSE_TDMA && ntunes == n,
	      "phase 2: four-slot grant refused (state %u tdma %u)", v.state, v.tdma);
	cc_alive = false;
	p25_follow_end(&f);
#endif
}

static void testFollowHand(void)
{
	static const uint16_t groups[] = { 200 };
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .site = 3 }, { .hz = HZ_CC2, .site = 3 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_SKIP_ENC, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ngroups = 1, .groups = groups, .ncc = 2, .cc = cc, .fallback_ms = 5000 };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	ntunes = nfallback = 0;
	now_ms = 1000;
	p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_HUNT && ntunes == 1 && tunes[0].hz == HZ_CC1 && tunes[0].what == P25_FOLLOW_TUNE_CONTROL,
	      "begin: hunting on the first: %u tunes", ntunes);
	// Before the receiver is there, nothing counts
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && view(&f).blocks == 0, "units of the old channel ignored");
	retune(&f);
	// Nothing heard: the next after the dwell
	run_ms(&f, P25_FOLLOW_DWELL_MS + 20);
	CHECK(ntunes == 2 && tunes[1].hz == HZ_CC2, "dwell: the second: %u tunes", ntunes);
	// Another system there: back to the first at once
	mk_net(b, 0x12345, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(ntunes == 3 && tunes[2].hz == HZ_CC1 && v.wrong_sys == 1 && v.state == P25_FOLLOW_HUNT, "wrong WACN: next");
	retune(&f);
	// (that was the pass: it waits on the first). A block of another NAC: not ours either
	mk_rfss(b, P25_TSBK_RFSS, SYSID, 3, 0x1004);
	p25_follow_tsbk(&f, b, 0x111, now_ms);
	CHECK(ntunes == 3 && view(&f).wrong_sys == 2, "another NAC");
	run_ms(&f, P25_FOLLOW_BACKOFF_MS + 20);
	CHECK(ntunes == 4 && tunes[3].hz == HZ_CC1, "the next pass: %u", ntunes);
	// RFSS status names the system but not its WACN: we wait for the identity, which then comes
	p25_follow_tsbk(&f, b, NAC, now_ms);
	run_ms(&f, P25_FOLLOW_DWELL_MS + 100);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && ntunes == 4, "signaling heard: the identity is waited for past the dwell");
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.cc == 0 && v.cc_hz == HZ_CC1 && v.wacn == WACN && v.sysid == SYSID &&
	      v.nac == NAC && v.op[P25_OP_NET_STS_BCST] == 2 && v.op[P25_OP_RFSS_STS_BCST] == 1, "control channel held");
	n = ntunes;
	cc_alive = true;

	// A grant for our group before its identifier is known: refused
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 5555);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.refused == P25_REFUSE_NO_IDEN && v.no_iden == 1 && ntunes == n, "no identifier");
	mk_iden(b, P25_OP_IDEN_UP, 1, 0, 851006250, 50);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).idens == 0x0002, "identifier 1 learned");
	// A group not ours: nothing
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 300, 5555);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n && view(&f).grants == 2, "another group: not followed");
	// Ours: to the voice channel, iden 1 channel 10
	mk_grant(b, P25_OP_GRP_V_GRANT, P25_SVC_EMERGENCY, 0x100A, 100, 5555);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_VOICE && ntunes == n + 1 && tunes[n].hz == HZ_VA && tunes[n].what == P25_FOLLOW_TUNE_GROUP &&
	      tunes[n].id == 100 && v.tg == 100 && v.src == 5555 && !v.enc, "followed to %u", tunes[n].hz);
	retune(&f);
	// Voice comes and goes for a while; the terminator brings us back
	for (unsigned k = 0; k < 10; k++) {
		run_ms(&f, 180);
		unit_duid(&f, k & 1 ? P25_DUID_LDU2 : P25_DUID_LDU1);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "on the voice channel while voice comes");
	// Terminators keep the channel for the reply
	for (unsigned k = 0; k < 10; k++) {
		run_ms(&f, 200);
		unit_duid(&f, k & 1 ? P25_DUID_TDU : P25_DUID_TDULC);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 1, "kept between overs");
	unit_duid(&f, P25_DUID_LDU1);
	run_ms(&f, 100);
	// Its release brings us back
	term_lc(&f, P25_LCF_RELEASE);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && ntunes == n + 2 && tunes[n + 1].hz == HZ_CC1 && v.follows == 1, "back on the release");
	retune(&f);
	// Terminators ahead of the first voice, released ones too: the call has not begun
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100A, 100, 0);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 3, "a new call's update is followed at once");
	retune(&f);
	for (unsigned k = 0; k < 8; k++) {
		run_ms(&f, 200);
		term_lc(&f, k & 1 ? P25_LCF_RELEASE : P25_LCF_GROUP);
	}
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 3, "terminators before the first voice");
	// Two units a millisecond apart: voice was heard, so a release still ends the call
	unit_duid(&f, P25_DUID_LDU1);
	now_ms++;
	unit_duid(&f, P25_DUID_TDU);
	term_lc(&f, P25_LCF_RELEASE);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 4, "a release right behind the voice");
	retune(&f);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	n += 2;
	run_ms(&f, 20);
	// Between overs with nothing heard: back sooner than from a call that fades, and not counted as one
	unit_duid(&f, P25_DUID_LDU1);
	run_ms(&f, 20);
	unit_duid(&f, P25_DUID_TDU);
	run_ms(&f, P25_FOLLOW_HANG_LOST_MS + 20);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 4 && !view(&f).voice_lost, "the channel went off between overs");
	retune(&f);
	// The site did not hold it to the hang time's end: an update is a new over's
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 5, "the reply's update followed after a fade");
	// Terminators without end: the hang time is the limit
	retune(&f);
	run_ms(&f, 20);
	unit_duid(&f, P25_DUID_LDU1);
	for (unsigned k = 0; k < 20 && view(&f).state == P25_FOLLOW_VOICE; k++) {
		run_ms(&f, 200);
		unit_duid(&f, P25_DUID_TDU);
	}
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 6, "hang time over");
	retune(&f);
	// Its updates go on for nobody: not joined again for a while, a new grant is
	p25_follow_tsbk(&f, b, NAC, now_ms);
	run_ms(&f, P25_FOLLOW_REJOIN_MS - 100);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 6, "a silent channel's updates skipped");
	// ... then looked at again and again, each look over at the first terminator (a released one too)
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100A, 100, 0);
	for (unsigned k = 0; k < 4; k++) {
		uint32_t left = f.t_left;

		while (view(&f).state == P25_FOLLOW_CONTROL && now_ms - left < 2 * P25_FOLLOW_SILENT_MS) {
			run_ms(&f, 100);
			p25_follow_tsbk(&f, b, NAC, now_ms);
		}
		CHECK(view(&f).state == P25_FOLLOW_VOICE && now_ms - left - P25_FOLLOW_REJOIN_MS <= 100, "silent channel: look %u after %u ms",
		      k, (unsigned)(now_ms - left));
		retune(&f);
		n++;
		if (k == 3)
			break;
		run_ms(&f, 100);
		term_lc(&f, k & 1 ? P25_LCF_RELEASE : P25_LCF_GROUP);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 7 && !f.look, "look %u: still nobody", k);
		retune(&f);
		n++;
	}
	// The late reply: stayed on, between its overs too
	run_ms(&f, 20);
	unit_duid(&f, P25_DUID_LDU2);
	run_ms(&f, 200);
	unit_duid(&f, P25_DUID_TDU);
	run_ms(&f, 200);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 6, "a late reply heard by a look: kept");
	n += 3;
	// The voice channel carries another group's call: back
	{
		p25_call_t c = { .nac = NAC, .have_lc = true, .lc = { .lcf = P25_LCF_GROUP, .tgid = 999, .src = 1 } };

		p25_follow_call(&f, &c, now_ms);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).wrong_call == 1 && ntunes == n + 4, "wrong call: back");
		retune(&f);
	}
	// Voice lost without a terminator
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 200, 6666);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 200 && ntunes == n + 5, "group list followed");
	retune(&f);
	run_ms(&f, P25_FOLLOW_VOICE_LOST_MS - 100);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "voice lost: not yet");
	run_ms(&f, 200);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.voice_lost == 1 && ntunes == n + 6 && tunes[n + 5].hz == HZ_CC1, "voice lost: back");
	retune(&f);
	// An encrypted grant is skipped, and its updates with it, for as long as they come
	mk_grant(b, P25_OP_GRP_V_GRANT, P25_SVC_PROTECTED, 0x100B, 100, 7777);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.refused == P25_REFUSE_ENC && v.enc_skip == 1 && ntunes == n + 6, "encrypted grant");
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100B, 100, 0);
	for (unsigned k = 0; k < 5; k++) {
		run_ms(&f, 900);
		p25_follow_tsbk(&f, b, NAC, now_ms);
	}
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 6, "its updates skipped while they come");
	// A call found encrypted on the voice channel (grant without the flag): back, its updates skipped
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100C, 100, 7778);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == n + 7, "a grant without the flag is followed");
	retune(&f);
	{
		p25_call_t c = { .nac = NAC, .have_alg = true, .algid = 0x84 };

		p25_follow_call(&f, &c, now_ms);
		v = view(&f);
		CHECK(v.state == P25_FOLLOW_CONTROL && v.enc && v.enc_skip == 2 && ntunes == n + 8, "found encrypted: back");
		retune(&f);
		mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100C, 100, 0);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 8, "its updates skipped");
	}
	// A two-slot channel: refused
	mk_iden(b, P25_OP_IDEN_UP_TDMA, 2, 3, 769006250, 100);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x2003, 100, 1);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.refused == P25_REFUSE_TDMA && v.tdma == 1 && v.idens == 0x0006 && ntunes == n + 8,
	      "two-slot channel refused");
	// A unit to unit call to us
	mk_grant(b, P25_OP_UU_V_GRANT, 0, 0x100D, OUR_UNIT, 4242);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_VOICE && v.unit_call && v.dst == OUR_UNIT && v.src == 4242 && ntunes == n + 9 &&
	      tunes[n + 8].what == P25_FOLLOW_TUNE_UNIT && tunes[n + 8].id == OUR_UNIT, "unit call to us");
	retune(&f);
	unit_duid(&f, P25_DUID_TDU);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "unit call: a terminator before the first voice");
	run_ms(&f, 10);
	unit_duid(&f, P25_DUID_LDU1);
	unit_duid(&f, P25_DUID_TDU);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "unit call: the first terminator after voice ends it");
	retune(&f);
	// Every group followed: an over's end is enough, others may be talking. The call's trailing updates are skipped
	cfg.flags |= P25_FOLLOW_ALL_GROUPS;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100E, 555, 1);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	unit_duid(&f, P25_DUID_TDU);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 555, "every group: followed");
	run_ms(&f, 10);
	unit_duid(&f, P25_DUID_LDU1);
	unit_duid(&f, P25_DUID_TDU);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "every group: back on the terminator");
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100E, 555, 0);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "every group: trailing update skipped");
	// With a hold the others wait anyway: a reply on the channel is heard, and the hold counts from the last voice
	cfg.hold_ms = 2000;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100E, 555, 1);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	for (unsigned k = 0; k < 2; k++) {
		run_ms(&f, 10);
		unit_duid(&f, P25_DUID_LDU1);
		uint32_t voice = now_ms;
		while (view(&f).state == P25_FOLLOW_VOICE && now_ms - voice < (k ? 5000u : 1200u)) {
			run_ms(&f, 100);
			unit_duid(&f, P25_DUID_TDU);
		}
		CHECK((view(&f).state == P25_FOLLOW_VOICE) == !k, "every group, held: over %u", k);
		CHECK(!k || (now_ms - voice >= 2000 && now_ms - voice <= 2600), "every group, held: left after %u ms",
		      (unsigned)(now_ms - voice));
	}
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100E, 555, 0);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "every group, held: the silent channel's update skipped");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100D, 777, 1);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 777, "every group: another one after the hold");
	retune(&f);
	call_done(&f);
	retune(&f);
	cfg.hold_ms = 0;
	cfg.flags &= (uint8_t)~P25_FOLLOW_ALL_GROUPS;
	n += 2 + 4;
	// ... and one between two others: not ours
	mk_grant(b, P25_OP_UU_V_GRANT, 0, 0x100D, 1, 2);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == n + 10, "unit call between others");

	// Control channels learned off air: an adjacent site and a secondary channel
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 4, 0x1010);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	mk_rfss(b, P25_TSBK_ADJ, 0x111, 4, 0x1011);	// another system's: not
	p25_follow_tsbk(&f, b, NAC, now_ms);
	mk_sccb(b, 0x1012);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	p25_follow_tsbk(&f, b, NAC, now_ms);	// once only
	CHECK(view(&f).learned == 2, "learned: %u", view(&f).learned);
	cc_alive = false;
	// The control channel goes: hunt from it, then the second, then the learned ones; a whole pass, then a wait
	n = ntunes;
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 20);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_HUNT && v.cc_lost == 1 && ntunes == n + 1 && tunes[n].hz == HZ_CC1, "lost: hunting");
	run_ms(&f, 3 * P25_FOLLOW_DWELL_MS + 50);
	CHECK(ntunes == n + 4 && tunes[n + 1].hz == HZ_CC2 && tunes[n + 2].hz == 851006250u + 16 * 6250 &&
	      tunes[n + 3].hz == 851006250u + 18 * 6250, "hunt order: %u %u %u", tunes[n + 1].hz, tunes[n + 2].hz,
	      tunes[n + 3].hz);
	run_ms(&f, P25_FOLLOW_DWELL_MS);
	CHECK(ntunes == n + 5 && tunes[n + 4].hz == HZ_CC1, "after a pass: wait on the last good one");
	run_ms(&f, P25_FOLLOW_BACKOFF_MS - 100);
	CHECK(ntunes == n + 5 && nfallback == 0, "waiting");
	run_ms(&f, 200);
	CHECK(ntunes == n + 6, "the next pass");
	run_ms(&f, 3000);
	CHECK(nfallback == 1, "fallback after %u ms: %u", cfg.fallback_ms, nfallback);
	// The waits double: count the tunes over a minute
	n = ntunes;
	run_ms(&f, 60000);
	CHECK(nfallback == 1 && ntunes - n < 40, "backoff: %u tunes in a minute", ntunes - n);
	// It answers again
	mk_net(b, WACN, SYSID);
	{
		uint32_t t0 = now_ms;

		while (view(&f).state != P25_FOLLOW_CONTROL && now_ms - t0 < 40000) {
			run_ms(&f, 100);
			if (!f.tuning && f.view.cc_hz == HZ_CC1)
				p25_follow_tsbk(&f, b, NAC, now_ms);
		}
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && !view(&f).fallback, "found again after %u ms", now_ms - t0);
	}
	p25_follow_end(&f);
	CHECK(view(&f).state == P25_FOLLOW_OFF, "off");
}

// The channel's talk group and its RX group list are both followed, and so is a group patched with the talk group
static void testFollowRxList(void)
{
	static const uint16_t groups[] = { 200, 300 };
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .site = 3 } };
	static const struct { uint16_t tg; bool followed; } want[] = {
		{ 999, false }, { 100, true }, { 200, true }, { 300, true }, { 258, true },
	};
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .ngroups = 2,
				 .groups = groups, .ncc = 1, .cc = cc };
	static const uint8_t patch[P25_TSBK_BYTES] = { 0, 0x90, 1, 2, 0, 99, 0, 98, 0, 100 };	// 100 joins 258
	uint8_t b[P25_TSBK_BYTES];

	for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
		ntunes = 0;
		cc_alive = false;
		p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
		retune(&f);
		mk_net(b, WACN, SYSID);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		mk_iden(b, P25_OP_IDEN_UP, 1, 0, 851006250, 50);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		p25_follow_tsbk(&f, patch, NAC, now_ms);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL, "control channel held");
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, want[i].tg, 5555);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		CHECK((view(&f).state == P25_FOLLOW_VOICE) == want[i].followed, "group %u: state %u", want[i].tg,
		      view(&f).state);
		p25_follow_end(&f);
	}
}

// Hold, a plan only, programmed identifiers and control channels by number, any system
// ── The transmit side: registration, affiliation, voice requests ──
static struct { uint32_t hz, at; uint8_t blk[P25_TSBK_BYTES]; } sends[64];
static unsigned nsends;
static bool send_refuse;
static bool h_send(uint32_t hz, const uint8_t blk[P25_TSBK_BYTES], void *ctx)
{
	(void)ctx;
	if (send_refuse)
		return false;
	if (nsends < 64) {
		sends[nsends].hz = hz;
		sends[nsends].at = now_ms;
		memcpy(sends[nsends].blk, blk, P25_TSBK_BYTES);
		nsends++;
	}
	return true;
}
static const p25_follow_hooks_t ahooks = { .tune = h_tune, .send = h_send };

static p25_isp_t last_isp(void)
{
	p25_isp_t m = { 0 };

	if (nsends)
		p25_isp_parse(sends[nsends - 1].blk, &m);
	return m;
}
static void answer(p25_follow_t *f, const p25_tsbk_t *m)
{
	uint8_t b[P25_TSBK_BYTES];

	p25_tsbk_make(m, b);
	p25_follow_tsbk(f, b, NAC, now_ms);
}
static void answer_reg(p25_follow_t *f, uint8_t rv)
{
	p25_tsbk_t m = { .kind = P25_TSBK_REG_RSP, .u.reg = { .rv = rv, .sysid = SYSID, .id = OUR_UNIT, .addr = OUR_UNIT } };

	answer(f, &m);
}
static void answer_aff(p25_follow_t *f, uint8_t gav, uint16_t tg)
{
	p25_tsbk_t m = { .kind = P25_TSBK_AFF_RSP, .u.aff = { .gav = gav, .ann = tg, .tg = tg, .dst = OUR_UNIT } };

	answer(f, &m);
}
static void answer_rsp(p25_follow_t *f, uint8_t kind, uint8_t svc, uint8_t reason)
{
	p25_tsbk_t m = { .kind = kind, .u.rsp = { .svc = svc, .reason = reason, .dst = OUR_UNIT } };

	answer(f, &m);
}
static void site_ident(p25_follow_t *f, uint8_t site)
{
	uint8_t b[P25_TSBK_BYTES];

	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(f, b, NAC, now_ms);
	mk_rfss(b, P25_TSBK_RFSS, SYSID, site, 0x1004);
	p25_follow_tsbk(f, b, NAC, now_ms);
}
// A TSDU of one network status block whose status symbols are ss, through the unit entry
static void cc_unit_ss(p25_follow_t *f, uint8_t ss)
{
	static uint8_t air[P25_UNIT_BYTES_MAX];
	uint8_t b[P25_TSBK_BYTES];
	p25_rx_unit_t u = { .duid = P25_DUID_TSDU, .nac = NAC, .nsyms = 180, .air = air };

	mk_net(b, WACN, SYSID);
	p25_unit_begin(air, 180, NAC, P25_DUID_TSDU, ss);
	p25_block_put(air, 0, b);
	p25_follow_unit(f, &u, now_ms);
}

#define HZ_CC1_IN	(HZ_CC1 - 45000000u)
#define HZ_VA_IN	(HZ_VA - 45000000u)

// An answer heard while the request still waits for its turn is not ours: nothing is taken before it went out
static void hold_request(p25_follow_t *f)
{
	while (f->acc.pend == 0xFF)	// (NO_OP)
		run_ms(f, 1);
	f->acc.t_next = now_ms + 150;
}

static void testAccessEarlyAnswers(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	ntunes = nsends = 0;
	now_ms = 9000;
	cc_alive = true;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	hold_request(&f);
	CHECK(nsends == 0 && view(&f).reg == P25_REG_WAIT, "registration queued, not sent: %u", nsends);
	answer_reg(&f, P25_RV_ACCEPT);
	answer_rsp(&f, P25_TSBK_DENY, P25_ISP_U_REG_REQ, 0x10);
	v = view(&f);
	CHECK(v.reg == P25_REG_WAIT && v.reg_ok == 0 && v.denials == 0, "answers before the request: not ours (%u)", v.reg);
	run_ms(&f, 200);
	CHECK(nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ, "the request goes out: %u", nsends);
	answer_reg(&f, P25_RV_ACCEPT);
	hold_request(&f);
	CHECK(nsends == 1 && view(&f).reg == P25_REG_AFF, "affiliation queued, not sent: %u", nsends);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	v = view(&f);
	CHECK(v.reg == P25_REG_AFF && v.aff_ok == 0, "an affiliation answer before the request: not ours");
	run_ms(&f, 200);
	CHECK(nsends == 2 && last_isp().opcode == P25_ISP_GRP_AFF_REQ, "the affiliation goes out: %u", nsends);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	CHECK(view(&f).reg == P25_REG_READY, "ready");
	// A group call granted to our own unit while we ask for nothing: not followed (not a call to listen to)
	n = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, OUR_UNIT);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(ntunes == n && view(&f).state == P25_FOLLOW_CONTROL && view(&f).follows == 0, "our own unit's grant: not followed");
	// A grant that names us before our request went out is not its answer: no voice channel, nothing keyed
	p25_follow_ptt(&f, true, now_ms);
	hold_request(&f);
	n = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, OUR_UNIT);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	answer_rsp(&f, P25_TSBK_QUEUED, P25_ISP_GRP_V_REQ, 0x2F);
	v = view(&f);
	CHECK(nsends == 2 && ntunes == n && v.req == P25_REQ_WAIT && v.req_grant == 0 && v.queued == 0 &&
	      v.state == P25_FOLLOW_CONTROL, "a grant before the request: not ours (%u)", v.req);
	run_ms(&f, 200);
	CHECK(nsends == 3 && last_isp().opcode == P25_ISP_GRP_V_REQ, "the voice request goes out: %u", nsends);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.req == P25_REQ_TALK && v.req_grant == 1 && ntunes == n + 1, "the grant after it: ours");
	p25_follow_end(&f);
}

// Accept invalid CRC (P25_FOLLOW_BAD_CRC): a block that fails its CRC is taken when the same block failed lately, and
// the transmit side waits while the last block taken failed
static void cc_block_bad(p25_follow_t *f, uint8_t b[P25_TSBK_BYTES])
{
	static uint8_t air[P25_UNIT_BYTES_MAX];
	p25_rx_unit_t u = { .duid = P25_DUID_TSDU, .nac = NAC, .nsyms = 180, .air = air };

	b[11] ^= 0x01;	// the CRC itself: the content stays right
	p25_unit_begin(air, 180, NAC, P25_DUID_TSDU, 0);
	p25_block_put(air, 0, b);
	p25_follow_unit(f, &u, now_ms);
}

static void cc_unit_bad(p25_follow_t *f)
{
	uint8_t b[P25_TSBK_BYTES];

	mk_net(b, WACN, SYSID);
	cc_block_bad(f, b);
}

static void testAcceptBadCrc(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX | P25_FOLLOW_BAD_CRC,
				 .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1,
				 .iden = iden };
	p25_follow_view_t v;

	for (int on = 1; on >= 0; on--) {
		cfg.flags = (uint8_t)(P25_FOLLOW_TX | (on ? P25_FOLLOW_BAD_CRC : 0));
		ntunes = nsends = 0;
		now_ms = 7000;
		cc_alive = false;
		p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
		retune(&f);
		cc_unit_bad(&f);
		v = view(&f);
		CHECK(v.crc_fail == 1 && v.crc_taken == 0 && v.blocks == 0, "the first one is dropped");
		cc_unit_bad(&f);
		v = view(&f);
		CHECK(v.crc_fail == 2 - (unsigned)on && v.crc_taken == (unsigned)on && v.unverified == (on != 0),
		      "the same block again: taken %d", on);
		CHECK(!on || (v.state == P25_FOLLOW_CONTROL && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_OFF),
		      "the control channel held on it, PTT off: %u", v.state);
		if (on) {
			run_ms(&f, 3000);
			CHECK(nsends == 0, "unverified: nothing sent (%u)", nsends);
			site_ident(&f, 3);
			run_ms(&f, 300);
			CHECK(!view(&f).unverified && nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ,
			      "a good block: registers (%u)", nsends);
			// Registered: a radio inhibit in a block that failed its CRC, taken the second time, is never
			// obeyed; a state kept across power-off needs a verified block
			answer_reg(&f, P25_RV_ACCEPT);
			p25_tsbk_t x = { .kind = P25_TSBK_EXT_FNCT, .last = true, .u.xfn = { .cls = P25_XFN_CLASS_UNIT,
					 .op = P25_XFN_INHIBIT, .arg = P25_WUID_FNE_DISPATCH, .dst = OUR_UNIT } };
			uint8_t b[P25_TSBK_BYTES];
			for (int i = 0; i < 2; i++) {
				p25_tsbk_make(&x, b);
				cc_block_bad(&f, b);
			}
			v = view(&f);
			CHECK(v.unverified && !v.inhibited && v.xfn_rx == 0, "an unverified inhibit: ignored");
		}
		p25_follow_end(&f);
	}
}

static void testAccess(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	p25_isp_t m;
	unsigned n;

	// Registration: once the control channel is held and its site heard, at its inbound frequency
	ntunes = nsends = 0;
	now_ms = 5000;
	cc_alive = true;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	CHECK(view(&f).reg == P25_REG_IDLE && p25_follow_can_talk(&f.view, cfg.flags) == P25_TALK_NO_CC, "begin: to register");
	site_ident(&f, 3);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "control channel held");
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 300);
	m = last_isp();
	CHECK(nsends == 1 && sends[0].hz == HZ_CC1_IN && m.opcode == P25_ISP_U_REG_REQ && m.src == OUR_UNIT &&
	      m.wacn == WACN && m.sysid == SYSID, "registration request sent: %u at %u", nsends, nsends ? sends[0].hz : 0);
	v = view(&f);
	CHECK(v.reg == P25_REG_WAIT && v.req == P25_REQ_IDLE && v.reg_tx == 1, "PTT before registration asks nothing");
	CHECK(p25_follow_can_talk(&v, cfg.flags) == P25_TALK_NOT_REG, "not registered");
	p25_follow_ptt(&f, false, now_ms);
	// No answer: sent again twice, then a pause of P25_ACC_RETRY_MS, then a new round
	run_ms(&f, 2 * (P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS));
	CHECK(nsends == 3 && view(&f).reg == P25_REG_WAIT, "two resends: %u", nsends);
	run_ms(&f, P25_ACC_ANSWER_MS + 20);
	v = view(&f);
	CHECK(nsends == 3 && v.reg == P25_REG_RETRY && v.timeouts == 1, "no answer: retry later (%u)", v.reg);
	run_ms(&f, P25_ACC_RETRY_MS - 1200);
	CHECK(nsends == 3, "the pause");
	run_ms(&f, 1600);
	CHECK(nsends == 4 && view(&f).reg == P25_REG_WAIT, "the next round: %u", nsends);
	// Accepted: affiliation to the talk group, then ready
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 200);
	m = last_isp();
	CHECK(nsends == 5 && m.opcode == P25_ISP_GRP_AFF_REQ && m.tg == 100 && m.src == OUR_UNIT && m.sysid == SYSID &&
	      view(&f).reg == P25_REG_AFF, "affiliation request");
	answer_aff(&f, P25_RV_ACCEPT, 300);	// another group's answer: not ours
	CHECK(view(&f).reg == P25_REG_AFF, "another group's affiliation ignored");
	answer_aff(&f, P25_RV_ACCEPT, 100);
	v = view(&f);
	CHECK(v.reg == P25_REG_READY && v.aff_tg == 100 && v.reg_ok == 1 && v.aff_ok == 1 &&
	      p25_follow_can_talk(&v, cfg.flags) == P25_TALK_OK, "ready");
	run_ms(&f, 3000);
	CHECK(nsends == 5, "ready: quiet");

	// A voice request granted: our voice channel, its transmit frequency, held without voice until the end
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 200);
	m = last_isp();
	CHECK(nsends == 6 && m.opcode == P25_ISP_GRP_V_REQ && m.tg == 100 && m.src == OUR_UNIT && view(&f).req == P25_REQ_WAIT,
	      "voice request");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4444);	// another unit's grant for our group: not ours
	n = ntunes;
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(ntunes == n && view(&f).state == P25_FOLLOW_CONTROL, "another unit's grant: not followed while we ask");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, OUR_UNIT);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(ntunes == n + 1 && tunes[n].hz == HZ_VA && tunes[n].what == P25_FOLLOW_TUNE_TALK && tunes[n].id == 100 &&
	      v.req == P25_REQ_TALK && v.state == P25_FOLLOW_VOICE && v.talk_hz == HZ_VA_IN && v.req_grant == 1,
	      "granted: %u tunes, talk at %u", ntunes - n, v.talk_hz);
	retune(&f);
	run_ms(&f, 5000);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).voice_lost == 0, "transmitting: no voice-lost timer");
	unit_duid(&f, P25_DUID_TDU);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "a terminator heard while we talk: ours to end");
	p25_follow_ptt(&f, false, now_ms);
	CHECK(view(&f).req == P25_REQ_TALK, "release while talking: the caller ends it");
	cfg.hold_ms = 3000;
	p25_follow_talk_end(&f, now_ms);
	cfg.hold_ms = 0;
	CHECK(f.hold_tg == 100 && f.t_hold == now_ms, "our own call: the hold counts from its end");
	v = view(&f);
	CHECK(v.req == P25_REQ_IDLE && v.state == P25_FOLLOW_CONTROL && tunes[ntunes - 1].hz == HZ_CC1 &&
	      tunes[ntunes - 1].what == P25_FOLLOW_TUNE_CONTROL, "talk end: back to the control channel");
	retune(&f);
	run_ms(&f, 500);

	// Queued, then granted
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 200);
	n = nsends;
	answer_rsp(&f, P25_TSBK_QUEUED, P25_ISP_GRP_V_REQ, 0x2F);
	CHECK(view(&f).req == P25_REQ_QUEUED && view(&f).queued == 1, "queued");
	run_ms(&f, 4000);
	CHECK(nsends == n && view(&f).req == P25_REQ_QUEUED, "queued: not sent again");
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).req == P25_REQ_TALK, "queued, then granted");
	retune(&f);
	p25_follow_talk_end(&f, now_ms);
	retune(&f);
	p25_follow_ptt(&f, false, now_ms);
	run_ms(&f, 500);

	// Denied
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 200);
	answer_rsp(&f, P25_TSBK_DENY, P25_ISP_U_REG_REQ, 0x10);	// for another request: not this one's answer
	CHECK(view(&f).req == P25_REQ_WAIT, "a deny of another request ignored");
	answer_rsp(&f, P25_TSBK_DENY, P25_ISP_GRP_V_REQ, 0x59);
	v = view(&f);
	CHECK(v.req == P25_REQ_DENIED && v.deny_svc == 0 && v.deny_reason == 0x59 && v.reg == P25_REG_READY, "denied");
	n = nsends;
	run_ms(&f, 3000);
	CHECK(nsends == n, "denied: not sent again");
	p25_follow_ptt(&f, false, now_ms);
	CHECK(view(&f).req == P25_REQ_IDLE, "released: idle");

	// No answer at all: three sends, then timed out
	n = nsends;
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 3 * (P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS) + 100);
	v = view(&f);
	CHECK(nsends == n + 3 && v.req == P25_REQ_TIMEOUT, "voice request timed out after %u sends", nsends - n);
	p25_follow_ptt(&f, false, now_ms);
	// Released before the grant: the grant that comes later is not taken
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 200);
	p25_follow_ptt(&f, false, now_ms);
	n = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, OUR_UNIT);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).req == P25_REQ_IDLE && tunes[ntunes - 1].what != P25_FOLLOW_TUNE_TALK, "a grant after release not taken");
	if (view(&f).state == P25_FOLLOW_VOICE) {	// (followed as a listener: back)
		retune(&f);
		call_done(&f);
		retune(&f);
	}
	run_ms(&f, 500);

	// PTT while following a call of our group: back to the control channel, the request from there
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4444);
	run_ms(&f, P25_FOLLOW_REJOIN_MS);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).req == P25_REQ_IDLE, "following our group's call");
	n = nsends;
	p25_follow_ptt(&f, true, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && tunes[ntunes - 1].hz == HZ_CC1 && view(&f).req == P25_REQ_WAIT,
	      "PTT on a voice channel: back to ask");
	run_ms(&f, 100);
	CHECK(nsends == n, "nothing sent before the control channel is heard again");
	retune(&f);
	run_ms(&f, 400);
	CHECK(nsends == n + 1 && last_isp().opcode == P25_ISP_GRP_V_REQ, "then the request");
	p25_follow_ptt(&f, false, now_ms);

	// The inbound channel busy (status symbols): the send waits until they say idle
	n = nsends;
	cc_alive = false;
	cc_unit_ss(&f, P25_SS_BUSY);
	p25_follow_ptt(&f, true, now_ms);
	for (unsigned k = 0; k < 20; k++) {
		run_ms(&f, 20);
		cc_unit_ss(&f, P25_SS_BUSY);
	}
	CHECK(nsends == n && view(&f).inb_busy > 0, "busy inbound: held back (%u)", view(&f).inb_busy);
	cc_unit_ss(&f, P25_SS_IDLE);
	run_ms(&f, 100);
	CHECK(nsends == n + 1, "idle inbound: sent");
	p25_follow_ptt(&f, false, now_ms);

	// The control channel lost and found on the same site: still registered. On another site: registers again
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 50);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && view(&f).reg == P25_REG_READY, "lost: registration stands");
	retune(&f);
	n = nsends;
	site_ident(&f, 3);
	cc_alive = true;
	run_ms(&f, 1000);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).reg == P25_REG_READY && nsends == n, "same site: no registration");
	cc_alive = false;
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 50);
	retune(&f);
	site_ident(&f, 4);
	cc_alive = true;
	run_ms(&f, 500);
	CHECK(view(&f).reg == P25_REG_WAIT && nsends == n + 1 && last_isp().opcode == P25_ISP_U_REG_REQ, "another site: registers");
	// Denied there: no talking, no more sends
	answer_reg(&f, P25_RV_DENY);
	v = view(&f);
	CHECK(v.reg == P25_REG_DENIED && v.deny_svc == P25_ISP_U_REG_REQ && v.deny_reason == P25_RV_DENY &&
	      p25_follow_can_talk(&v, cfg.flags) == P25_TALK_NOT_REG, "registration denied");
	n = nsends;
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 15000);
	CHECK(nsends == n && view(&f).req == P25_REQ_IDLE, "denied: silent");
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// Requests without registration (P25_FOLLOW_NO_REG); a send the caller refuses counts and is retried
	cfg.flags = P25_FOLLOW_TX | P25_FOLLOW_NO_REG;
	nsends = 0;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	run_ms(&f, 3000);
	v = view(&f);
	CHECK(nsends == 0 && v.reg == P25_REG_OFF && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_OK, "no registration");
	send_refuse = true;
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 200);
	CHECK(view(&f).send_fail == 1 && nsends == 0, "send refused");
	send_refuse = false;
	run_ms(&f, P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS);
	CHECK(nsends == 1 && last_isp().opcode == P25_ISP_GRP_V_REQ, "sent again");
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// The transmit side off (a listen-only system): nothing sent, PTT can't talk
	cfg.flags = 0;
	nsends = 0;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	v = view(&f);
	CHECK(nsends == 0 && v.reg == P25_REG_OFF && v.req == P25_REQ_IDLE && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_OFF,
	      "listen only");
	p25_follow_end(&f);

	// A control channel with no inbound frequency (no offset known): no transmit side there
	static const p25_follow_iden_t iden0[P25_FOLLOW_IDENS] = { [1] = { .base_hz = 851006250u, .spacing_hz = 6250 } };
	cfg.flags = P25_FOLLOW_TX;
	cfg.iden = iden0;
	nsends = 0;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	run_ms(&f, 1000);
	v = view(&f);
	CHECK(nsends == 0 && v.reg == P25_REG_NO_TX && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_OFF, "no inbound frequency");
	// ... until an identifier update off air gives the offset (the VHF/UHF form: in channel spacings)
	{
		p25_tsbk_t im = { .kind = P25_TSBK_IDEN, .u.iden = { .id = 1, .form = P25_OP_IDEN_UP_VU, .base = 851006250u / 5,
								    .spacing = 50, .tx_off = -7200, .bw_khz8 = 100 } };
		answer(&f, &im);
	}
	cc_alive = true;
	run_ms(&f, 500);
	CHECK(view(&f).cc_lost == 0 && nsends == 1 && sends[0].hz == HZ_CC1_IN, "offset learned: registers at %u", nsends ? sends[0].hz : 0);
	p25_follow_end(&f);
	// The same found again after a loss; and with no registration, PTT's try must not start one
	for (int no_reg = 0; no_reg < 2; no_reg++) {
		p25_tsbk_t im = { .kind = P25_TSBK_IDEN, .u.iden = { .id = 1, .form = P25_OP_IDEN_UP_VU, .base = 851006250u / 5,
								    .spacing = 50, .tx_off = -7200, .bw_khz8 = 100 } };
		cfg.flags = (uint8_t)(P25_FOLLOW_TX | (no_reg ? P25_FOLLOW_NO_REG : 0));
		nsends = 0;
		p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
		retune(&f);
		site_ident(&f, 3);
		p25_follow_ptt(&f, no_reg, now_ms);
		run_ms(&f, 1000);
		CHECK(nsends == 0 && view(&f).reg == P25_REG_NO_TX, "no inbound frequency: %u", view(&f).reg);
		p25_follow_ptt(&f, false, now_ms);
		if (!no_reg) {
			cc_alive = false;
			run_ms(&f, P25_FOLLOW_CC_LOST_MS + 50);
			retune(&f);
			site_ident(&f, 3);
			CHECK(view(&f).cc_lost == 1 && view(&f).reg == P25_REG_IDLE, "found again: %u", view(&f).reg);
			cc_alive = true;
		}
		answer(&f, &im);
		run_ms(&f, 500);
		CHECK(no_reg ? nsends == 0 && view(&f).reg == P25_REG_OFF : nsends == 1, "%u sent, %u", nsends, view(&f).reg);
		p25_follow_end(&f);
	}
	cc_alive = false;
}

// ── Extended functions: radio inhibit, uninhibit and check (TIA-102.AABD-B 13) ──
// Changes of view.inhibited, counted by the test from the view after each step
static unsigned ninhibit;
static bool inhibit_on;
static void inhibit_seen(const p25_follow_t *f)
{
	if (f->view.inhibited != inhibit_on) {
		ninhibit++;
		inhibit_on = f->view.inhibited;
	}
}
static const p25_follow_hooks_t ihooks = { .tune = h_tune, .send = h_send };

static void xfn_cmd(p25_follow_t *f, uint8_t cls, uint8_t op, uint32_t dst)
{
	p25_tsbk_t m = { .kind = P25_TSBK_EXT_FNCT, .last = true,
			 .u.xfn = { .cls = cls, .op = op, .arg = P25_WUID_FNE_DISPATCH, .dst = dst } };

	answer(f, &m);
	inhibit_seen(f);
}
static void ack_fne(p25_follow_t *f, uint8_t svc, uint32_t dst)
{
	p25_tsbk_t m = { .kind = P25_TSBK_ACK_FNE, .last = true,
			 .u.rsp = { .aiv = true, .svc = svc, .info = P25_WUID_SYSTEM, .dst = dst } };

	answer(f, &m);
}
// The sends since n that are extended function responses
static unsigned xfn_sends(unsigned n, uint8_t op)
{
	unsigned k = 0;

	for (; n < nsends; n++) {
		p25_isp_t m;

		if (p25_isp_parse(sends[n].blk, &m) && m.opcode == P25_ISP_EXT_FNCT_RSP && m.xop == op)
			k++;
	}
	return k;
}
// Registered and affiliated to talk group 100 on control channel 1
static void inhibit_ready(p25_follow_t *f, const p25_follow_cfg_t *cfg)
{
	ntunes = nsends = ninhibit = 0;
	inhibit_on = false;
	now_ms = 5000;
	cc_alive = true;
	p25_follow_begin(f, cfg, &ihooks, NULL, now_ms);
	retune(f);
	site_ident(f, 3);
	run_ms(f, 300);
	answer_reg(f, P25_RV_ACCEPT);
	run_ms(f, 300);
	answer_aff(f, P25_RV_ACCEPT, 100);
}

static void testInhibit(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	p25_isp_t m;
	unsigned n, t;

	inhibit_ready(&f, &cfg);
	CHECK(view(&f).reg == P25_REG_READY && !view(&f).inhibited, "inhibit: ready");

	// Another unit's command, and a class that is not the unit controls: nothing
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT + 1);
	xfn_cmd(&f, 0x02, P25_XFN_INHIBIT, OUR_UNIT);
	run_ms(&f, 2000);
	CHECK(nsends == n && ninhibit == 0 && !view(&f).inhibited, "another unit's or another class's command ignored");

	// The control for the inhibited regroup check below: the same patch and implicit grant, not inhibited, are
	// followed, so that check cannot pass by the messages never reaching a tune
	static const uint8_t cpatch[P25_TSBK_BYTES] = { 0, 0x90, 1, 2, 0, 99, 0, 98, 0, 100 };
	t = ntunes;
	p25_follow_tsbk(&f, cpatch, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 258, 4444);
	b[0] = 2;
	b[1] = 0x90;
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(f.supergroup == 258 && ntunes > t && v.state == P25_FOLLOW_VOICE && v.tg == 258,
	      "not inhibited: regroup grant followed (%u tunes)", ntunes - t);
	p25_follow_end(&f);
	inhibit_ready(&f, &cfg);

	// Inhibit: the state at once, the acknowledgment from the control channel's inbound frequency
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
	v = view(&f);
	CHECK(v.inhibited && ninhibit == 1 && inhibit_on && v.xfn_rx == 1, "inhibited");
	CHECK(p25_follow_can_talk(&v, cfg.flags) == P25_TALK_INHIBITED, "inhibited: no talk");
	run_ms(&f, 300);
	m = last_isp();
	CHECK(nsends == n + 1 && sends[n].hz == HZ_CC1_IN && m.opcode == P25_ISP_EXT_FNCT_RSP && m.xcls == 0 &&
	      m.xop == (P25_XFN_INHIBIT | P25_XFN_ACK) && m.xarg == P25_WUID_FNE_DISPATCH && m.src == OUR_UNIT &&
	      view(&f).xfn_tx == 1, "inhibit acknowledged");
	// Without the FNE's acknowledgment: sent P25_ACC_TRIES times in all, then quiet
	run_ms(&f, P25_ACC_TRIES * (P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS));
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == P25_ACC_TRIES && view(&f).inhibited, "resent %u times",
	      xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK));
	run_ms(&f, 5000);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == P25_ACC_TRIES && view(&f).inhibited, "then quiet, still inhibited");

	// Inhibited: PTT asks nothing, a grant for our group is not followed, the registration's answers still count
	n = nsends;
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 500);
	p25_follow_ptt(&f, false, now_ms);
	CHECK(nsends == n && view(&f).req == P25_REQ_IDLE, "inhibited: PTT asks nothing");
	t = ntunes;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4444);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(ntunes == t && view(&f).state == P25_FOLLOW_CONTROL, "inhibited: grant not followed");
	// ... nor the implicit grant of a regroup patch (100 joins 258) that is announced meanwhile
	static const uint8_t patch[P25_TSBK_BYTES] = { 0, 0x90, 1, 2, 0, 99, 0, 98, 0, 100 };
	p25_follow_tsbk(&f, patch, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 258, 4444);
	b[0] = 2;
	b[1] = 0x90;
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(f.supergroup == 258 && ntunes == t && view(&f).state == P25_FOLLOW_CONTROL,
	      "inhibited: regroup grant not followed");

	// The command repeated: acknowledged again; the FNE's acknowledgment of it ends the resends
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
	run_ms(&f, 300);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == 1 && ninhibit == 1, "repeat acknowledged, no new state");
	ack_fne(&f, P25_ISP_U_REG_REQ, OUR_UNIT);	// another request's acknowledgment
	ack_fne(&f, P25_ISP_EXT_FNCT_RSP, OUR_UNIT + 1);	// another unit's
	CHECK(view(&f).xfn_acked == 0, "another acknowledgment not taken");
	ack_fne(&f, P25_ISP_EXT_FNCT_RSP, OUR_UNIT);
	CHECK(view(&f).xfn_acked == 1, "the FNE acknowledged");
	run_ms(&f, 5000);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == 1, "no resend after the FNE's acknowledgment");

	// Radio check while inhibited: answered once, with no resend
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_CHECK, OUR_UNIT);
	run_ms(&f, 5000);
	CHECK(xfn_sends(n, P25_XFN_CHECK | P25_XFN_ACK) == 1 && nsends == n + 1 && view(&f).inhibited,
	      "radio check answered once: %u", nsends - n);

	// A radio check while an inhibit's acknowledgment is owed: the inhibit's goes, the check is left for its repeat
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_CHECK, OUR_UNIT);
	run_ms(&f, 300);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == 1 && xfn_sends(n, P25_XFN_CHECK | P25_XFN_ACK) == 0,
	      "check doesn't displace the inhibit's acknowledgment");
	run_ms(&f, P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == 2, "inhibit's acknowledgment still resent");
	ack_fne(&f, P25_ISP_EXT_FNCT_RSP, OUR_UNIT);
	run_ms(&f, 5000);
	CHECK(xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == 2 && xfn_sends(n, P25_XFN_CHECK | P25_XFN_ACK) == 0,
	      "then quiet");

	// Detach: not a feature here; counted, not answered
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_DETACH, OUR_UNIT);
	run_ms(&f, 2000);
	CHECK(nsends == n && view(&f).inhibited, "detach not answered");

	// Uninhibit: acknowledged, the state cleared, the talk group affiliated again
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_UNINHIBIT, OUR_UNIT);
	v = view(&f);
	CHECK(!v.inhibited && ninhibit == 2 && !inhibit_on, "uninhibited");
	run_ms(&f, 300);
	ack_fne(&f, P25_ISP_EXT_FNCT_RSP, OUR_UNIT);
	run_ms(&f, 500);
	CHECK(xfn_sends(n, P25_XFN_UNINHIBIT | P25_XFN_ACK) == 1 && nsends == n + 2 && last_isp().opcode == P25_ISP_GRP_AFF_REQ &&
	      view(&f).reg == P25_REG_AFF, "uninhibit acknowledged, then affiliation (%u sends)", nsends - n);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	CHECK(p25_follow_can_talk(&f.view, cfg.flags) == P25_TALK_OK, "uninhibited: talk");

	// Uninhibit when not inhibited: acknowledged, nothing else
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_UNINHIBIT, OUR_UNIT);
	run_ms(&f, 300);
	CHECK(xfn_sends(n, P25_XFN_UNINHIBIT | P25_XFN_ACK) == 1 && ninhibit == 2 && view(&f).reg == P25_REG_READY,
	      "uninhibit when not inhibited: acknowledged only");
	ack_fne(&f, P25_ISP_EXT_FNCT_RSP, OUR_UNIT);

	// Before the system accepted our registration the unit ID is not our WUID there: an inhibit is ignored. Then the
	// acknowledgment of a radio check goes ahead of an affiliation waiting for its answer, which still stands after it
	ntunes = nsends = ninhibit = 0;
	inhibit_on = false;
	now_ms = 5000;
	p25_follow_begin(&f, &cfg, &ihooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	run_ms(&f, 300);
	CHECK(nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ && view(&f).reg == P25_REG_WAIT, "registering");
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
	run_ms(&f, 300);
	CHECK(nsends == 1 && !view(&f).inhibited && view(&f).xfn_rx == 0, "not registered: inhibit ignored");
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 500);
	CHECK(nsends == 2 && last_isp().opcode == P25_ISP_GRP_AFF_REQ && view(&f).reg == P25_REG_AFF, "affiliating");
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_CHECK, OUR_UNIT);
	run_ms(&f, 300);
	CHECK(nsends == 3 && last_isp().opcode == P25_ISP_EXT_FNCT_RSP && view(&f).reg == P25_REG_AFF,
	      "acknowledgment ahead of the affiliation's answer");
	answer_aff(&f, P25_RV_ACCEPT, 100);
	CHECK(view(&f).reg == P25_REG_READY && !view(&f).inhibited, "affiliation answered after the acknowledgment");

	// Begun inhibited (the radio kept it): registers, does not affiliate, cannot talk
	cfg.talk_group = 100;
	cfg.inhibited = true;
	ntunes = nsends = ninhibit = 0;
	inhibit_on = false;
	now_ms = 5000;
	p25_follow_begin(&f, &cfg, &ihooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	run_ms(&f, 300);
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 2000);
	v = view(&f);
	CHECK(v.inhibited && v.reg == P25_REG_READY && v.aff_tg == 0 && nsends == 1 && ninhibit == 0 &&
	      p25_follow_can_talk(&v, cfg.flags) == P25_TALK_INHIBITED, "begun inhibited: registered, no affiliation");
	// Cleared by the radio (reprogramming): no response sent, the talk group affiliated
	p25_follow_set_inhibited(&f, false, now_ms);
	run_ms(&f, 500);
	CHECK(!view(&f).inhibited && nsends == 2 && last_isp().opcode == P25_ISP_GRP_AFF_REQ && view(&f).xfn_tx == 0,
	      "cleared by the radio: affiliation, nothing else");
	// Inhibited with that affiliation waiting for its answer: it ends, and only the acknowledgment goes
	n = nsends;
	xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
	run_ms(&f, P25_ACC_TRIES * (P25_ACC_ANSWER_MS + 4 * P25_ACC_GAP_MS));
	v = view(&f);
	CHECK(v.inhibited && v.reg == P25_REG_READY && nsends > n &&
	      xfn_sends(n, P25_XFN_INHIBIT | P25_XFN_ACK) == nsends - n, "inhibited mid-affiliation: it ends (%u sends)",
	      nsends - n);

	// A system the radio only listens to, blocked (programmed as WACN $BEE00, and naming it) or receive only: its unit
	// IDs aren't ours, the command is ignored
	static const uint8_t listen[] = { P25_FOLLOW_TX, 0 };
	static const uint32_t listen_wacn[] = { P25_WACN_NO_TX, WACN };
	for (unsigned i = 0; i < sizeof listen; i++) {
		cfg.inhibited = false;
		cfg.flags = listen[i];
		cfg.wacn = listen_wacn[i];
		ntunes = nsends = ninhibit = 0;
		inhibit_on = false;
		now_ms = 5000;
		p25_follow_begin(&f, &cfg, &ihooks, NULL, now_ms);
		retune(&f);
		mk_net(b, listen_wacn[i], SYSID);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		mk_rfss(b, P25_TSBK_RFSS, SYSID, 3, 0x1004);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		xfn_cmd(&f, P25_XFN_CLASS_UNIT, P25_XFN_INHIBIT, OUR_UNIT);
		run_ms(&f, 5000);
		v = view(&f);
		CHECK(!v.inhibited && ninhibit == 0 && nsends == 0 && v.xfn_rx == 0 && (i != 0 || v.reg == P25_REG_BLOCKED),
		      "%s: ignored", i == 0 ? "blocked system" : "receive only");
		p25_follow_end(&f);
	}
}

// Nothing goes out on a control channel before its network status broadcast verified the WACN and system ID
// (TIA-102.AABD-B 5), and nothing at all on a system whose WACN is $BEE00: not registration, not a request, and no
// answer or later broadcast lifts it until the follower restarts
static void site_ident_w(p25_follow_t *f, uint32_t wacn, uint8_t site)
{
	uint8_t b[P25_TSBK_BYTES];

	mk_net(b, wacn, SYSID);
	p25_follow_tsbk(f, b, NAC, now_ms);
	mk_rfss(b, P25_TSBK_RFSS, SYSID, site, 0x1004);
	p25_follow_tsbk(f, b, NAC, now_ms);
}

static void testWacnBlocked(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX,
				 .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	// Every WACN in $BEE00..$BEEFF is blocked, its neighbors and "any" are not
	CHECK(p25_wacn_no_tx(0xBEE00) && p25_wacn_no_tx(0xBEE5A) && p25_wacn_no_tx(0xBEEFF) && !p25_wacn_no_tx(0xBEDFF) &&
	      !p25_wacn_no_tx(0xBEF00) && !p25_wacn_no_tx(WACN) && !p25_wacn_no_tx(P25_FOLLOW_WACN_ANY), "blocked WACNs");

	// The site's RFSS status alone holds the control channel (any WACN) but sends nothing, PTT included
	ntunes = nsends = 0;
	now_ms = 20000;
	cc_alive = false;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	p25_follow_ptt(&f, true, now_ms);
	for (unsigned k = 0; k < 20; k++) {
		mk_rfss(b, P25_TSBK_RFSS, SYSID, 3, 0x1004);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		run_ms(&f, 200);
	}
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && nsends == 0 && !v.sys_ok && v.reg == P25_REG_IDLE &&
	      p25_follow_can_talk(&v, cfg.flags) == P25_TALK_NO_CC, "no network status: silent (%u sent, reg %u)", nsends, v.reg);
	p25_follow_ptt(&f, false, now_ms);
	// The network status broadcast verifies it: registration, affiliation, ready
	site_ident_w(&f, WACN, 3);
	cc_alive = true;
	run_ms(&f, 300);
	CHECK(nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ && view(&f).sys_ok, "verified: registers (%u)", nsends);
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 200);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	CHECK(view(&f).reg == P25_REG_READY && nsends == 2, "ready");

	// The control channel held turns to $BEEFF: blocked, a request in hand dropped, answers and PTT change nothing
	p25_follow_ptt(&f, true, now_ms);
	hold_request(&f);
	n = nsends;
	cc_wacn = 0xBEEFF;
	mk_net(b, cc_wacn, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && v.req == P25_REQ_IDLE && !v.sys_ok && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED,
	      "$BEEFF: blocked (reg %u req %u)", v.reg, v.req);
	run_ms(&f, 15000);
	answer_reg(&f, P25_RV_ACCEPT);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	CHECK(nsends == n && view(&f).reg == P25_REG_BLOCKED, "blocked: nothing sent (%u)", nsends - n);
	// Another WACN later, the control channel lost and found again: still blocked until a restart
	cc_wacn = WACN;
	run_ms(&f, 1000);
	cc_alive = false;
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 50);
	retune(&f);
	site_ident_w(&f, WACN, 4);
	cc_alive = true;
	run_ms(&f, 3000);
	v = view(&f);
	CHECK(nsends == n && v.reg == P25_REG_BLOCKED && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED,
	      "latched until restart (%u sent)", nsends - n);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// Requests without registration: $BEE5A heard first, nothing goes out
	cfg.flags = P25_FOLLOW_TX | P25_FOLLOW_NO_REG;
	nsends = 0;
	cc_wacn = 0xBEE5A;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident_w(&f, cc_wacn, 3);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	v = view(&f);
	CHECK(nsends == 0 && v.reg == P25_REG_BLOCKED && v.req == P25_REQ_IDLE && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED,
	      "no registration, $BEE5A: silent (%u)", nsends);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// The system programmed as $BEE00: blocked before a block is heard, and on its control channel
	cfg.flags = P25_FOLLOW_TX;
	cfg.wacn = cc_wacn = P25_WACN_NO_TX;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED, "programmed $BEE00: blocked");
	retune(&f);
	site_ident_w(&f, P25_WACN_NO_TX, 3);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && nsends == 0 && view(&f).reg == P25_REG_BLOCKED,
	      "programmed $BEE00: followed, silent (%u)", nsends);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// Accept invalid CRC is a flag of its own, not a block
	cfg.wacn = P25_FOLLOW_WACN_ANY;
	cc_wacn = WACN;
	cfg.flags = P25_FOLLOW_TX | P25_FOLLOW_BAD_CRC;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	CHECK(view(&f).reg == P25_REG_IDLE, "accept invalid CRC: not blocked (reg %u)", view(&f).reg);
	p25_follow_end(&f);

	// A restart on another system: registers as usual
	cfg.flags = P25_FOLLOW_TX;
	cc_wacn = WACN;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident_w(&f, WACN, 3);
	run_ms(&f, 300);
	CHECK(nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ, "restart, another system: registers (%u)", nsends);
	p25_follow_end(&f);
	cc_alive = false;
}

// A packet of the extended network status broadcast through the unit entry; bad: its data block damaged
static void pdu_net_sys(p25_follow_t *f, uint32_t wacn, uint16_t sysid, bool bad)
{
	static uint8_t air[P25_UNIT_BYTES_MAX];
	uint8_t hdr[P25_TSBK_BYTES], data[P25_TSBK_BYTES];
	p25_tsbk_t m = { .kind = P25_TSBK_NET, .u.net = { .lra = 1, .wacn = wacn, .sysid = sysid, .ch = 0x1004 } };
	p25_rx_unit_t u = { .duid = P25_DUID_PDU, .nac = NAC, .nsyms = p25_blocks_syms(2), .air = air };

	p25_mbt_net_make(&m, hdr, data);
	if (bad)
		data[8] ^= 0x01;	// (a packet CRC bit: the trellis decodes it as sent)
	p25_unit_begin(air, u.nsyms, NAC, P25_DUID_PDU, P25_SS_IDLE);
	p25_block_put(air, 0, hdr);
	p25_block_put(air, 1, data);
	p25_follow_unit(f, &u, now_ms);
}
static void pdu_net(p25_follow_t *f, uint32_t wacn, bool bad) { pdu_net_sys(f, wacn, SYSID, bad); }

// The extended network status broadcast verifies a control channel as the abbreviated one does, and names $BEE00
static void testWacnExtended(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX,
				 .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	// A site that sends only the extended form: verified by it, registers
	ntunes = nsends = 0;
	now_ms = 40000;
	cc_alive = false;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	for (unsigned k = 0; k < 10; k++) {
		mk_rfss(b, P25_TSBK_RFSS, SYSID, 3, 0x1004);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		pdu_net(&f, WACN, true);	// damaged: not taken
		run_ms(&f, 200);
	}
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && !v.sys_ok && nsends == 0, "damaged packets only: silent (%u)", nsends);
	pdu_net(&f, WACN, false);
	run_ms(&f, 300);
	v = view(&f);
	CHECK(v.sys_ok && v.wacn == WACN && nsends == 1 && last_isp().opcode == P25_ISP_U_REG_REQ,
	      "extended form: verified, registers (%u)", nsends);
	// ... and names $BEE80 later: blocked
	n = nsends;
	pdu_net(&f, 0xBEE80, false);
	for (unsigned k = 0; k < 20; k++) {
		mk_rfss(b, P25_TSBK_RFSS, SYSID, 3, 0x1004);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		run_ms(&f, 200);
	}
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && nsends == n && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED,
	      "extended $BEE80: blocked (reg %u)", v.reg);
	p25_follow_end(&f);

	// While hunting, the extended form alone is the system's identity: held, and blocked at once
	nsends = 0;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	pdu_net(&f, 0xBEE01, false);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 3000);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && v.wacn == 0xBEE01 && nsends == 0, "hunt, extended $BEE01: state %u reg %u",
	      v.state, v.reg);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);
}

// A voice unit (LDU1 or TDULC) whose link control is the network status broadcast naming wacn (LCO 36)
static void lc_put(p25_follow_t *f, uint8_t duid, const uint8_t raw[P25_LC_BYTES])
{
	static uint8_t air[P25_UNIT_BYTES_MAX];
	p25_rx_unit_t u = { .duid = duid, .nac = NAC, .nsyms = duid == P25_DUID_LDU1 ? P25_LDU_SYMS : P25_TDULC_SYMS,
			    .air = air };

	p25_unit_begin(air, u.nsyms, NAC, duid, P25_SS_IDLE);
	if (duid == P25_DUID_LDU1)
		p25_ldu_lc_put(air, raw);
	else
		p25_tdulc_put(air, raw);
	p25_follow_unit(f, &u, now_ms);
}
static void lc_net(p25_follow_t *f, uint8_t duid, uint32_t wacn)
{
	uint8_t raw[P25_LC_BYTES] = { 0x40 | 36, 0, (uint8_t)(wacn >> 12), (uint8_t)(wacn >> 4),
				      (uint8_t)((wacn & 0x0F) << 4 | SYSID >> 8), (uint8_t)SYSID, 0x10, 0x04, 0x70 };

	lc_put(f, duid, raw);
}

// The network status broadcast in a voice channel's link control names $BEE00: blocked as on the control channel
static void testWacnLinkControl(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX,
				 .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	static const uint8_t duids[] = { P25_DUID_LDU1, P25_DUID_TDULC };

	for (unsigned d = 0; d < 2; d++) {
		ntunes = nsends = 0;
		now_ms = 60000 + d * 60000;
		cc_wacn = WACN;
		cc_alive = true;
		p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
		retune(&f);
		site_ident_w(&f, WACN, 3);
		run_ms(&f, 300);
		answer_reg(&f, P25_RV_ACCEPT);
		run_ms(&f, 200);
		answer_aff(&f, P25_RV_ACCEPT, 100);
		CHECK(view(&f).reg == P25_REG_READY && nsends == 2, "%u: ready", d);
		// Another unit's call of our group: followed; its link control names $BEE00
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4444);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		retune(&f);
		CHECK(view(&f).state == P25_FOLLOW_VOICE, "%u: following", d);
		lc_net(&f, P25_DUID_LDU1, WACN);
		CHECK(view(&f).reg == P25_REG_READY, "%u: another WACN in link control: nothing changes", d);
		lc_net(&f, duids[d], 0xBEEFF);
		CHECK(view(&f).reg == P25_REG_BLOCKED, "%u: $BEEFF in link control: blocked (reg %u)", d, view(&f).reg);
		if (tune_pending)
			retune(&f);
		p25_follow_ptt(&f, true, now_ms);
		run_ms(&f, 5000);
		CHECK(nsends == 2 && p25_follow_can_talk(&f.view, cfg.flags) == P25_TALK_BLOCKED, "%u: silent (%u)", d, nsends);
		p25_follow_ptt(&f, false, now_ms);
		p25_follow_end(&f);
	}
	cc_alive = false;
}

// An adjacent site learned from the abbreviated broadcast (one WACN with this site's, TIA-102.AABC-D 6.2.2.1): the
// follower moves there when this site goes; that site naming $BEE00 gets nothing, registration included
static void testWacnNeighbor(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX,
				 .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden };
	const uint32_t hz_adj = 851006250u + 16 * 6250;	// channel 0x1010
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	ntunes = nsends = 0;
	now_ms = 200000;
	cc_wacn = WACN;
	cc_alive = true;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident_w(&f, WACN, 3);
	run_ms(&f, 300);
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 200);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 4, 0x1010);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).reg == P25_REG_READY && view(&f).learned == 1 && nsends == 2, "ready, the adjacent site learned");
	// This site goes; the adjacent one answers, naming $BEE00
	n = nsends;
	cc_alive = false;
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 20);
	for (uint32_t t0 = now_ms; view(&f).state != P25_FOLLOW_CONTROL && now_ms - t0 < 20000;) {
		run_ms(&f, 100);
		if (!f.tuning && f.view.cc_hz == hz_adj)
			site_ident_w(&f, 0xBEE42, 4);
	}
	cc_wacn = 0xBEE42;
	cc_alive = true;
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.cc_hz == hz_adj && v.reg == P25_REG_BLOCKED && nsends == n,
	      "adjacent site, $BEE42: state %u at %u, reg %u, %u sent", v.state, v.cc_hz, v.reg, nsends - n);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);
	cc_wacn = WACN;
	cc_alive = false;
}

static void testFollowOptions(void)
{
	static const uint16_t groups[] = { 200 };
	static p25_follow_iden_t idens[P25_FOLLOW_IDENS];
	static const p25_follow_cc_t cc[] = { { .chan = 0x1004 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = P25_FOLLOW_SYSID_ANY, .nac = P25_NAC_ANY,
				 .flags = P25_FOLLOW_PLAN_ONLY, .talk_group = 100, .ngroups = 1, .groups = groups, .ncc = 1,
				 .cc = cc, .iden_set = 0x0002, .iden = idens, .hold_ms = 3000 };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;

	idens[1] = (p25_follow_iden_t){ .base_hz = 851006250, .spacing_hz = 6250 };
	ntunes = 0;
	now_ms = 0;
	p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
	CHECK(ntunes == 1 && tunes[0].hz == HZ_CC1, "control channel by number: %u", tunes[0].hz);
	retune(&f);
	// Any system: the first block decoded holds it
	mk_iden(b, P25_OP_IDEN_UP, 1, 0, 852006250, 50);	// the air says otherwise: the programmed plan stands
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	mk_iden(b, P25_OP_IDEN_UP, 3, 0, 852006250, 50);	// and a plan only learns nothing
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	v = view(&f);
	CHECK(v.state == P25_FOLLOW_CONTROL && v.nac == 0x5A5 && v.idens == 0x0002, "any system held; plan only");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x300A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).refused == P25_REFUSE_NO_IDEN, "identifier 3 not learned");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && tunes[ntunes - 1].hz == HZ_VA, "programmed plan used");
	retune(&f);
	call_done(&f);
	retune(&f);
	// Hold: between overs the radio stays that long
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	retune(&f);
	run_ms(&f, 10);
	unit_duid(&f, P25_DUID_LDU1);
	uint32_t voice = now_ms;
	while (view(&f).state == P25_FOLLOW_VOICE && now_ms - voice < 6000) {
		run_ms(&f, 100);
		unit_duid(&f, P25_DUID_TDU);
	}
	CHECK(now_ms - voice >= 3000 && now_ms - voice <= 3600, "hold: stayed %u ms between overs", (unsigned)(now_ms - voice));
	retune(&f);
	// ... and after a fade it counts from the return: the group has its time to come back
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	retune(&f);
	run_ms(&f, 10);
	unit_duid(&f, P25_DUID_LDU1);
	run_ms(&f, P25_FOLLOW_VOICE_LOST_MS + 100);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "hold: faded");
	retune(&f);
	run_ms(&f, 2500);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100B, 200, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "hold: another group waits after a fade");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	retune(&f);
	call_done(&f);
	retune(&f);
	// Looks at a channel held for nobody don't start the hold again: another group of ours is heard meanwhile
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	retune(&f);
	run_ms(&f, 10);
	unit_duid(&f, P25_DUID_LDU1);
	voice = now_ms;
	uint32_t nlook = 0, other = 0;
	while (now_ms - voice < 12000) {
		run_ms(&f, 100);
		if (view(&f).state == P25_FOLLOW_VOICE) {
			if (view(&f).tg == 200) {
				other = now_ms - voice;
				break;
			}
			unit_duid(&f, P25_DUID_TDU);
			if (view(&f).state == P25_FOLLOW_CONTROL)
				nlook++;
		} else {
			mk_grant(b, P25_OP_GRP_V_UPDT, 0, 0x100A, 100, 0);
			p25_follow_tsbk(&f, b, 0x5A5, now_ms);
			if (view(&f).state == P25_FOLLOW_CONTROL && now_ms - voice > 5500) {
				mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100B, 200, 1);
				p25_follow_tsbk(&f, b, 0x5A5, now_ms);
			}
		}
		if (f.tuning)
			retune(&f);
	}
	CHECK(nlook && other && other < 6000, "another group after %u ms, %u looks before", (unsigned)other, (unsigned)nlook);
	call_done(&f);
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	run_ms(&f, 3100);
	mk_net(b, 1, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	retune(&f);
	call_done(&f);
	retune(&f);
	// Only group 100 for 3 s
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100B, 200, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "hold: another group of ours waits");
	run_ms(&f, 500);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "hold: still");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "hold: the held group is followed");
	retune(&f);
	call_done(&f);
	retune(&f);
	run_ms(&f, 3100);
	// (the control channel was lost meanwhile: nothing came; feed it again)
	mk_net(b, 1, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100B, 200, 1);
	p25_follow_tsbk(&f, b, 0x5A5, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 200, "hold over");
	retune(&f);
	// The longest call
	cfg.call_max_ms = 2000;
	run_ms(&f, 800);
	unit_duid(&f, P25_DUID_LDU1);
	run_ms(&f, 800);
	unit_duid(&f, P25_DUID_LDU1);
	CHECK(view(&f).state == P25_FOLLOW_VOICE, "a long call goes on");
	run_ms(&f, 500);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "the longest call ends");
	p25_follow_end(&f);
}

// Random input: never a crash, never a tune to nothing
static void testFuzz(void)
{
	static p25_follow_iden_t idens[P25_FOLLOW_IDENS];
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1 }, { .chan = 0x1005 } };
	static p25_follow_t f;
	static uint8_t air[P25_UNIT_BYTES_MAX];
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = P25_FOLLOW_SYSID_ANY, .nac = P25_NAC_ANY,
				 .flags = P25_FOLLOW_ALL_GROUPS, .unit_id = 7, .ncc = 2, .cc = cc, .iden_set = 0x8001,
				 .iden = idens, .hold_ms = 500, .fallback_ms = 2000 };
	unsigned zero = 0, bad_state = 0, voice = 0, tunes_seen = 0;

	idens[0] = (p25_follow_iden_t){ .base_hz = 851006250, .spacing_hz = 12500 };
	idens[15] = (p25_follow_iden_t){ .base_hz = 0xFFFF0000u, .spacing_hz = 0x7FFFF, .slots = 4, .tdma = true };
	for (unsigned pass = 0; pass < 2; pass++) {
		ntunes = 0;
		now_ms = 0;
		p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
		for (unsigned i = 0; i < 200000; i++) {
			unsigned r = rng() % 16;

			now_ms += rng() % 50;
			if (tune_pending && (rng() & 3)) {
				retune(&f);
			} else if (r < 6) {
				// A sealed block: a valid CRC, random content (most of the standard's opcodes)
				uint8_t b[P25_TSBK_BYTES];

				for (unsigned k = 0; k < 10; k++)
					b[k] = (uint8_t)rng();
				if (rng() & 1)
					b[1] = 0;
				p25_tsbk_seal(b);
				p25_follow_tsbk(&f, b, (uint16_t)(rng() & 0xFFF), now_ms);
			} else if (r < 10) {
				// A unit of noise
				p25_rx_unit_t u = { .duid = (uint8_t)(rng() & 15), .nac = (uint16_t)(rng() & 0xFFF), .air = air };

				u.nsyms = (uint16_t)(rng() % (P25_UNIT_SYMS_MAX + 1));
				for (unsigned k = 0; k < sizeof(air); k++)
					air[k] = (uint8_t)rng();
				p25_follow_unit(&f, &u, now_ms);
			} else if (r < 12) {
				p25_call_t c = { .have_lc = rng() & 1, .have_alg = rng() & 1, .algid = (uint8_t)rng() };

				c.lc.lcf = (uint8_t)(rng() & 1 ? P25_LCF_GROUP : P25_LCF_UNIT);
				c.lc.tgid = (uint16_t)rng();
				c.lc.src = rng() & 0xFFFFFF;
				p25_follow_call(&f, &c, now_ms);
			} else {
				p25_follow_tick(&f, now_ms);
			}
			if (f.view.state > P25_FOLLOW_VOICE || f.view.cc == 0xFF)
				bad_state++;
			if (f.view.state == P25_FOLLOW_VOICE)
				voice++;
			for (; tunes_seen < ntunes; tunes_seen++)
				if (!tunes[tunes_seen].hz)
					zero++;
			if (ntunes >= 300)
				ntunes = tunes_seen = 0;
		}
		p25_follow_end(&f);
		cfg.flags = P25_FOLLOW_SKIP_ENC;
		cfg.talk_group = 1;
	}
	CHECK(zero == 0 && bad_state == 0, "fuzz: %u tunes to 0 Hz, %u bad states", zero, bad_state);
	CHECK(voice > 0, "fuzz reached voice channels");
}

// ── Whole systems on the air ──
// Symbols are on one clock for every channel: symbol k at k / 4800 s. The tap runs at 8 kHz: sample n at n / 8000 s,
// so sample n sits at 3n - 5k in 1/24000 s from symbol k's center
#define RATE		8000
#define HSPAN		8		// symbols of pulse each side
#define RING		2048
static double pulse[2 * HSPAN * 5 + 1];

static void pulse_init(void)
{
	double alpha = p25_air_mode.profile.shape_param / 100.0, f1 = 4800 * (1 - alpha) / 2, f2 = 4800 * (1 + alpha) / 2;
	double sum = 0;

	// TIA-102.BAAA-A 9.3: the raised cosine times the shaper (pi f T) / sin(pi f T), sampled at 24 kHz
	for (int i = 0; i <= 2 * HSPAN * 5; i++) {
		double t = (double)(i - HSPAN * 5) / 24000, v = 0;

		for (double f = 2.5; f < f2; f += 5) {
			double hf = f < f1 ? 1 : 0.5 + 0.5 * cos(M_PI * (f - f1) / (f2 - f1)), x = M_PI * f / 4800;

			v += hf * x / sin(x) * cos(2 * M_PI * f * t);
		}
		pulse[i] = v;
		sum += v;
	}
	for (int i = 0; i <= 2 * HSPAN * 5; i++)
		pulse[i] *= 5 / sum;
}

// A system's control channel content
typedef struct {
	uint16_t nac;
	uint32_t wacn;
	uint16_t sysid;
	uint8_t site;
	uint16_t adj_ch, sccb_ch;	// advertised control channels, 0 none
} sys_t;

// A call on a system: granted at t0, voice on its channel from t0 + 100 ms to t1, a terminator at t1 if term
typedef struct {
	const sys_t *sys;
	uint16_t ch;
	uint16_t tg;
	uint32_t src;
	uint8_t svc;
	bool enc, term;
	uint32_t t0, t1;
	// What the air did
	uint32_t ldus;
} call_t;

enum { TX_CC, TX_VOICE };
typedef struct {
	uint32_t hz;
	uint8_t kind;
	const sys_t *sys;
	uint32_t off_ms;	// a control channel stops at this time (0: never)
	uint32_t made;		// symbols made
	uint8_t sym[RING];
	bool on[RING];		// a carrier under the symbol
	uint32_t units, rot;
	int call;		// voice: the call on air, -1 none
	uint8_t ldu;
} tx_t;

static call_t *calls;
static unsigned ncalls;

static uint32_t sym_ms(uint32_t k) { return (uint32_t)((uint64_t)k * 5 / 24); }

static void tx_add(tx_t *t, const uint8_t *unit, uint16_t nsyms, bool on)
{
	for (uint16_t i = 0; i < nsyms; i++, t->made++) {
		t->sym[t->made % RING] = unit ? air_sym_get(unit, i) : (uint8_t)(rng() & 3);
		t->on[t->made % RING] = on;
	}
}

static void cc_unit(tx_t *t)
{
	static uint8_t unit[P25_UNIT_BYTES_MAX];
	const sys_t *s = t->sys;
	uint32_t ms = sym_ms(t->made);
	uint8_t b[3][P25_TSBK_BYTES];
	unsigned n = 0;

	if (t->off_ms && ms >= t->off_ms) {
		tx_add(t, NULL, 48, false);
		return;
	}
	t->units++;
	if (t->units % 13 == 0) {
		// A multi-block trunking packet: its header and two data blocks
		p25_mbt_t h = { .format = P25_PDU_FMT_AMBTC, .sap = 61, .mfid = 0, .blocks = 2, .opcode = 0x3C };

		p25_unit_begin(unit, p25_blocks_syms(3), s->nac, P25_DUID_PDU, P25_SS_IDLE);
		p25_mbt_make(&h, b[0]);
		p25_block_put(unit, 0, b[0]);
		for (unsigned k = 1; k < 3; k++) {
			for (unsigned i = 0; i < P25_TSBK_BYTES; i++)
				b[k][i] = (uint8_t)rng();
			p25_block_put(unit, (uint8_t)k, b[k]);
		}
		tx_add(t, unit, p25_blocks_syms(3), true);
		return;
	}
	// Grants for the calls being set up, updates for the ones under way
	for (unsigned i = 0; i < ncalls && n < 3; i++) {
		const call_t *c = &calls[i];

		if (c->sys != s || ms < c->t0 || ms >= c->t1)
			continue;
		if (ms < c->t0 + 400)
			mk_grant(b[n++], P25_OP_GRP_V_GRANT, c->svc, c->ch, c->tg, c->src);
		else if (t->units % 3 == 0)
			mk_grant(b[n++], P25_OP_GRP_V_UPDT, 0, c->ch, c->tg, 0);
	}
	// The broadcasts in turn
	while (n < 1 + t->units % 3) {
		switch (t->rot++ % 10) {
		case 0: mk_net(b[n], s->wacn, s->sysid); break;
		case 1: mk_rfss(b[n], P25_TSBK_RFSS, s->sysid, s->site, 0x1004); break;
		case 2: mk_iden(b[n], P25_OP_IDEN_UP, 1, 0, 851006250, 50); break;
		case 3: mk_iden(b[n], P25_OP_IDEN_UP_TDMA, 2, 3, 852006250, 100); break;
		case 4:
			if (!s->adj_ch)
				continue;
			mk_rfss(b[n], P25_TSBK_ADJ, s->sysid, (uint8_t)(s->site + 1), s->adj_ch);
			break;
		case 5:
			if (!s->sccb_ch)
				continue;
			mk_sccb(b[n], s->sccb_ch);
			break;
		case 6: {
			p25_tsbk_t m = { .kind = P25_TSBK_SYS_SRV, .u.svc = { .avail = 0x1F, .supp = 0x1F } };

			p25_tsbk_make(&m, b[n]);
			break;
		}
		case 7:	// a manufacturer's block, with a grant's opcode and our group in it: not a grant
			mk_grant(b[n], P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
			b[n][1] = 0x90;
			p25_tsbk_seal(b[n]);
			break;
		case 8:	// a protected one
			mk_grant(b[n], P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 1);
			b[n][0] |= P25_TSBK_P;
			p25_tsbk_seal(b[n]);
			break;
		default:	// one not decoded here
			blk_hand(b[n], 0x28, 0);
			p25_tsbk_seal(b[n]);
			break;
		}
		n++;
	}
	for (unsigned k = 0; k < n; k++) {
		b[k][0] = (uint8_t)((b[k][0] & 0x7F) | (k == n - 1 ? P25_TSBK_LB : 0));
		p25_tsbk_seal(b[k]);
	}
	p25_unit_begin(unit, p25_blocks_syms((uint8_t)n), s->nac, P25_DUID_TSDU, P25_SS_IDLE);
	for (unsigned k = 0; k < n; k++)
		p25_block_put(unit, (uint8_t)k, b[k]);
	tx_add(t, unit, p25_blocks_syms((uint8_t)n), true);
}

static void voice_unit(tx_t *t)
{
	static uint8_t unit[P25_UNIT_BYTES_MAX];
	uint32_t ms = sym_ms(t->made);
	uint8_t lcraw[P25_LC_BYTES], v[P25_IMBE_BYTES];

	if (t->call < 0) {
		for (unsigned i = 0; i < ncalls; i++) {
			const call_t *c = &calls[i];

			if (c->ch != (t->hz == HZ_VA ? 0x100A : 0x100C) || ms < c->t0 + 100 || ms >= c->t1)
				continue;
			// Its header
			uint8_t hdr[P25_HDR_BYTES] = { 0 };

			t->call = (int)i;
			t->ldu = 0;
			hdr[10] = c->enc ? 0x84 : P25_ALGID_CLEAR;
			hdr[13] = (uint8_t)(c->tg >> 8);
			hdr[14] = (uint8_t)c->tg;
			p25_unit_begin(unit, P25_HDU_SYMS, c->sys->nac, P25_DUID_HDU, P25_SS_UNKNOWN);
			p25_hdu_put(unit, hdr);
			tx_add(t, unit, P25_HDU_SYMS, true);
			return;
		}
		tx_add(t, NULL, 48, false);
		return;
	}
	call_t *c = &calls[t->call];

	if (ms >= c->t1) {
		if (c->term) {
			p25_lc_t lc = { .lcf = P25_LCF_GROUP, .tgid = c->tg, .src = c->src };

			p25_lc_build(&lc, lcraw);
			p25_unit_begin(unit, P25_TDULC_SYMS, c->sys->nac, P25_DUID_TDULC, P25_SS_UNKNOWN);
			p25_tdulc_put(unit, lcraw);
			tx_add(t, unit, P25_TDULC_SYMS, true);
		} else {
			tx_add(t, NULL, 48, false);
		}
		t->call = -1;
		return;
	}
	p25_unit_begin(unit, P25_LDU_SYMS, c->sys->nac, t->ldu & 1 ? P25_DUID_LDU2 : P25_DUID_LDU1, P25_SS_UNKNOWN);
	for (uint8_t n = 0; n < P25_VOICE_FRAMES; n++) {
		for (unsigned k = 0; k < P25_IMBE_BYTES; k++)
			v[k] = (uint8_t)rng();
		p25_ldu_voice_put(unit, n, v);
	}
	if (t->ldu & 1) {
		uint8_t es[P25_ES_BYTES] = { 0 };

		es[9] = c->enc ? 0x84 : P25_ALGID_CLEAR;
		p25_ldu_es_put(unit, es);
	} else {
		p25_lc_t lc = { .lcf = P25_LCF_GROUP, .tgid = c->tg, .src = c->src };

		p25_lc_build(&lc, lcraw);
		p25_ldu_lc_put(unit, lcraw);
	}
	t->ldu++;
	c->ldus++;
	tx_add(t, unit, P25_LDU_SYMS, true);
}

static tx_t txs[4];
static unsigned ntx;

static tx_t *tx_at(uint32_t hz)
{
	for (unsigned i = 0; i < ntx; i++)
		if (txs[i].hz == hz)
			return &txs[i];
	return NULL;
}

// Every transmitter runs whether we listen or not
static void tx_run(uint32_t k_to)
{
	for (unsigned i = 0; i < ntx; i++)
		while (txs[i].made <= k_to)
			(txs[i].kind == TX_CC ? cc_unit : voice_unit)(&txs[i]);
}

// ── The receiver: a provider on the soft modem, tuned where the follower says ──
static air_softmodem_t modem;
static air_event_cb_t prov_cb;
static void *prov_ctx;
static uint32_t prov_us;
static uint16_t told_cpk;

static void modem_out(const air_chunk_t *c, void *ctx)
{
	air_event_t e = { .kind = AIR_EV_RX, .t_us = prov_us, .chunk = c };

	(void)ctx;
	if (prov_cb)
		prov_cb(&e, prov_ctx);
}
static uint32_t pr_fit(const air_profile_t *p) { return p->sym_rate == 4800 ? AIR_FIT_RX | AIR_FIT_SOFT : 0; }
static bool pr_open(const air_profile_t *p, air_event_cb_t cb, void *ctx)
{
	prov_cb = cb;
	prov_ctx = ctx;
	return air_softmodem_rx_open(&modem, p, RATE, told_cpk, 0, modem_out, NULL);
}
static void pr_close(void) { prov_cb = NULL; }
static void pr_restart(void) { air_softmodem_rx_reset(&modem); }
static bool pr_no(void) { return false; }
static bool pr_queue(const air_tx_chunk_t *c) { (void)c; return false; }
static uint8_t pr_space(void) { return 0; }
static void pr_nothing(void) { }
static uint32_t pr_now(void) { return prov_us; }
static const hal_air_t prov = { .fit = pr_fit, .open = pr_open, .close = pr_close, .rx_restart = pr_restart,
				.tx_begin = pr_no, .tx_queue = pr_queue, .tx_space = pr_space, .tx_end = pr_nothing,
				.tx_abort = pr_nothing, .now_us = pr_now, .tx_chunk_syms = 144, .tx_queue_depth = 4,
				.tx_lead_ms = 60, .time_accuracy_us = 100 };

typedef struct {
	p25_engine_t eng;
	p25_engine_cfg_t ecfg;
	p25_follow_t fol;
	uint32_t starts, frames, bad_frames, ends;
	uint16_t last_tg;
	uint32_t last_src;
} rig_t;
static rig_t rig;

static void e_start(const p25_call_t *c, void *ctx) { (void)ctx; rig.starts++; rig.last_tg = c->lc.tgid; rig.last_src = c->lc.src; }
static void e_update(const p25_call_t *c, void *ctx) { (void)ctx; rig.last_tg = c->lc.tgid; rig.last_src = c->lc.src; }
static void e_voice(const uint8_t imbe[P25_IMBE_BYTES], uint8_t errs, void *ctx)
{
	(void)imbe;
	(void)ctx;
	rig.frames++;
	if (P25_VOICE_ERRS_BAD(errs))
		rig.bad_frames++;
}
static void e_end(void *ctx) { (void)ctx; rig.ends++; }
static void e_unit(const p25_rx_unit_t *u, void *ctx) { (void)ctx; p25_follow_unit(&rig.fol, u, now_ms); }
static void e_call(const p25_call_t *c, void *ctx) { (void)ctx; p25_follow_call(&rig.fol, c, now_ms); }
static const p25_engine_hooks_t ehooks = { .rx_start = e_start, .rx_update = e_update, .rx_voice = e_voice,
					   .rx_end = e_end, .rx_unit = e_unit, .rx_call = e_call };

// Run the air from now_ms to end_ms, tuned to tuned_hz; sigma: noise in counts at cpk counts per kHz
static uint32_t tuned_hz;
static uint64_t sample_n;

static void air_run(uint32_t end_ms, double cpk, double sigma)
{
	static int16_t buf[240];

	while (now_ms < end_ms) {
		tx_t *t = tx_at(tuned_hz);
		uint32_t t_us = prov_us;

		for (unsigned i = 0; i < 240; i++, sample_n++) {
			int64_t c3 = (int64_t)(3 * sample_n);
			uint32_t kc = (uint32_t)((c3 + 2) / 5), klo = (uint32_t)(c3 / 5 > HSPAN ? c3 / 5 - HSPAN : 0);
			double v = 0;

			tx_run(kc + HSPAN + 1);
			if (!t || !t->on[kc % RING]) {
				v = 2.5 * cpk * gauss();	// no carrier: discriminator noise
			} else {
				for (uint32_t k = klo; k <= kc + HSPAN; k++) {
					int64_t d = c3 - 5 * (int64_t)k;

					if (d >= -5 * HSPAN && d <= 5 * HSPAN)
						v += air_sym_level(t->sym[k % RING]) * 600.0 * pulse[d + 5 * HSPAN];
				}
				v = v / 1000 * cpk + sigma * gauss();
			}
			buf[i] = (int16_t)lround(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		prov_us += 30000;
		now_ms += 30;
		air_softmodem_rx(&modem, buf, 240, t_us);
		p25_follow_tick(&rig.fol, now_ms);
		if (tune_pending) {
			// The radio core's task: retune, set the squelch for the call, then tell the engine and the follower
			const typeof(tunes[0]) *w = &tunes[ntunes - 1];

			tune_pending = false;
			tuned_hz = w->hz;
			rig.ecfg.rx_tgid = w->what == P25_FOLLOW_TUNE_GROUP ? (uint16_t)w->id : 0;
			p25_engine_set(&rig.eng, &rig.ecfg);
			p25_engine_retuned(&rig.eng);
			p25_follow_retuned(&rig.fol, now_ms);
		}
	}
}

static void rig_begin(const p25_follow_cfg_t *cfg, uint16_t told)
{
	memset(&rig, 0, sizeof(rig));
	told_cpk = told;
	ntunes = nfallback = 0;
	tune_pending = false;
	now_ms = 0;
	sample_n = 0;
	prov_us = 0xFFFF0000u;	// the clock wraps inside the run
	rig.ecfg = (p25_engine_cfg_t){ .rx_nac = cfg->nac, .tx_nac = cfg->nac, .unit_id = cfg->unit_id, .trunk = true };
	CHECK(p25_engine_begin(&rig.eng, &prov, &rig.ecfg, &ehooks, NULL), "engine begins");
	p25_follow_begin(&rig.fol, cfg, &fhooks, NULL, now_ms);
	// The first tune: at once
	tune_pending = false;
	tuned_hz = tunes[0].hz;
	p25_engine_retuned(&rig.eng);
	p25_follow_retuned(&rig.fol, now_ms);
}

static void rig_end(void)
{
	p25_follow_end(&rig.fol);
	p25_engine_end(&rig.eng);
}

static unsigned tunes_to(uint32_t hz)
{
	unsigned n = 0;

	for (unsigned i = 0; i < ntunes; i++)
		n += tunes[i].hz == hz;
	return n;
}

#define HZ_DEAD		851012500u
#define HZ_VB		851081250u	// iden 1 channel 12
#define HZ_CC3		851043750u	// iden 1 channel 6: a secondary control channel

static const struct { double cpk, sigma; uint16_t told; const char *what; } levels[] = {
	{ 2000, 0, 2000, "clean" },	// counts per kHz: the outer symbol is 3600, the noise of no carrier 5000 rms
	{ 2000, 250, 2000, "noise 250" },
	{ 2000, 500, 2000, "noise 500" },
	{ 2000, 800, 2000, "noise 800" },	// some blocks lost: near the edge (at 1500 nothing locks)
	{ 1700, 250, 0, "unknown scale, noise 250" },
};

// A system with calls of every kind: hunt past a dead channel, follow ours, skip the rest
static void testAirSystem(void)
{
	static const sys_t sys = { .nac = NAC, .wacn = WACN, .sysid = SYSID, .site = 3, .adj_ch = 0x1010, .sccb_ch = 0x1006 };
	static const p25_follow_cc_t cc[] = { { .hz = HZ_DEAD }, { .hz = HZ_CC1 } };
	static const uint16_t groups[] = { 300 };
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_SKIP_ENC, .unit_id = OUR_UNIT,
				 .talk_group = 100, .ngroups = 1, .groups = groups, .ncc = 2, .cc = cc };
	static call_t script[6];

	for (unsigned l = 0; l < sizeof(levels) / sizeof(levels[0]); l++) {
		p25_follow_view_t v;
		uint32_t back_ms = 0, frames1;

		script[0] = (call_t){ &sys, 0x100A, 100, 1001, 0, false, true, 4000, 7000, 0 };	// ours: followed
		script[1] = (call_t){ &sys, 0x100C, 200, 1002, 0, false, true, 7500, 9500, 0 };	// another group
		script[2] = (call_t){ &sys, 0x100A, 300, 1003, P25_SVC_PROTECTED, true, true, 10000, 12000, 0 };	// encrypted
		script[3] = (call_t){ &sys, 0x100C, 100, 1004, 0, true, true, 12500, 14500, 0 };	// encrypted, unflagged
		script[4] = (call_t){ &sys, 0x2003, 100, 1005, 0, false, true, 15000, 16000, 0 };	// two-slot
		script[5] = (call_t){ &sys, 0x100A, 300, 1006, 0, false, false, 17000, 20000, 0 };	// fades out
		calls = script;
		ncalls = 6;
		memset(txs, 0, sizeof(txs));
		txs[0] = (tx_t){ .hz = HZ_CC1, .kind = TX_CC, .sys = &sys, .call = -1 };
		txs[1] = (tx_t){ .hz = HZ_VA, .kind = TX_VOICE, .sys = &sys, .call = -1 };
		txs[2] = (tx_t){ .hz = HZ_VB, .kind = TX_VOICE, .sys = &sys, .call = -1 };
		ntx = 3;
		rig_begin(&cfg, levels[l].told);
		air_run(3900, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		CHECK(v.state == P25_FOLLOW_CONTROL && v.cc_hz == HZ_CC1 && v.wacn == WACN && v.sysid == SYSID && v.rfss == 1 &&
		      v.site == 3 && (v.idens & 0x0006) == 0x0006 && v.learned == 2, "%s: control channel held, %u tunes",
		      levels[l].what, ntunes);
		CHECK(ntunes >= 2 && tunes[0].hz == HZ_DEAD && tunes[1].hz == HZ_CC1, "%s: the dead one first", levels[l].what);
		// Our call
		air_run(7000, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		frames1 = rig.frames;
		CHECK(v.follows == 1 && rig.starts == 1 && rig.last_tg == 100 && rig.last_src == 1001, "%s: our call heard: follows %u starts %u tg %u",
		      levels[l].what, v.follows, rig.starts, rig.last_tg);
		while (now_ms < 8000 && view(&rig.fol).state == P25_FOLLOW_VOICE)
			air_run(now_ms + 30, levels[l].cpk, levels[l].sigma);
		back_ms = now_ms - 7000;
		// The rest
		air_run(23000, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		printf("  air, %s: on the control channel %u ms after the terminator; frames %u of %u LDUs (bad frames in the run %u); blocks %u, CRC failed %u; "
		       "follows %u, encrypted skipped %u, two-slot %u, voice lost %u, packets %u, mfr %u\n", levels[l].what,
		       back_ms, frames1, script[0].ldus, rig.bad_frames, v.blocks, v.crc_fail, v.follows, v.enc_skip, v.tdma,
		       v.voice_lost, v.mbt, v.mfr);
		CHECK(back_ms <= P25_FOLLOW_HANG_LOST_MS + 200, "%s: back %u ms after the terminator", levels[l].what, back_ms);
		CHECK(frames1 >= (script[0].ldus - 3) * 9 && frames1 <= script[0].ldus * 9, "%s: frames %u of %u LDUs",
		      levels[l].what, frames1, script[0].ldus);
		CHECK(tunes_to(HZ_VB) == 1 && tunes_to(HZ_VA) == 2, "%s: tunes VA %u VB %u", levels[l].what, tunes_to(HZ_VA),
		      tunes_to(HZ_VB));
		// Only the unflagged encrypted call took us to its channel, and nothing was played of it
		CHECK(v.follows == 3 && v.enc_skip >= 2 && v.tdma >= 1 && v.voice_lost == 1 && v.state == P25_FOLLOW_CONTROL &&
		      v.cc_hz == HZ_CC1 && v.cc_lost == 0 && v.hunts == 1, "%s: follows %u enc %u tdma %u lost %u cc_lost %u hunts %u",
		      levels[l].what, v.follows, v.enc_skip, v.tdma, v.voice_lost, v.cc_lost, v.hunts);
		// (a fading call can be started again by the call layer as its units come and go)
		CHECK(rig.starts >= 2 && rig.last_tg == 300 && rig.last_src == 1006, "%s: calls played %u", levels[l].what, rig.starts);
		CHECK(v.mbt > 0 && v.mfr > 0 && v.op[0x28] > 0 && v.grants > 0 && v.op[P25_OP_IDEN_UP_TDMA] > 0,
		      "%s: signaling counted", levels[l].what);
		CHECK(v.crc_fail * 25 <= v.blocks, "%s: CRC failed %u of %u", levels[l].what, v.crc_fail, v.blocks);
		rig_end();
	}
}

// The control channel goes off the air: a secondary one learned off air takes over. Then another system only, and
// the fallback
static void testAirLoss(void)
{
	static const sys_t sys = { .nac = NAC, .wacn = WACN, .sysid = SYSID, .site = 3, .sccb_ch = 0x1006 };
	static const sys_t other = { .nac = NAC, .wacn = WACN, .sysid = 0x111, .site = 9 };
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1 } };
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .ncc = 1, .cc = cc,
				 .fallback_ms = 4000 };
	static call_t script[1];

	for (unsigned l = 0; l < 3; l++) {
		p25_follow_view_t v;

		script[0] = (call_t){ &sys, 0x100A, 100, 1001, 0, false, true, 8500, 10500, 0 };
		calls = script;
		ncalls = 1;
		memset(txs, 0, sizeof(txs));
		txs[0] = (tx_t){ .hz = HZ_CC1, .kind = TX_CC, .sys = &sys, .off_ms = 3000, .call = -1 };
		txs[1] = (tx_t){ .hz = HZ_CC3, .kind = TX_CC, .sys = &sys, .call = -1 };
		txs[2] = (tx_t){ .hz = HZ_VA, .kind = TX_VOICE, .sys = &sys, .call = -1 };
		ntx = 3;
		rig_begin(&cfg, levels[l].told);
		air_run(2900, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		CHECK(v.state == P25_FOLLOW_CONTROL && v.cc_hz == HZ_CC1 && v.learned == 1, "%s: held, secondary learned",
		      levels[l].what);
		air_run(7500, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		CHECK(v.state == P25_FOLLOW_CONTROL && v.cc_hz == HZ_CC3 && v.cc_lost == 1, "%s: the secondary took over: %u Hz",
		      levels[l].what, v.cc_hz);
		air_run(11500, levels[l].cpk, levels[l].sigma);
		v = view(&rig.fol);
		CHECK(v.follows == 1 && rig.starts == 1 && rig.last_tg == 100 && v.state == P25_FOLLOW_CONTROL && v.cc_hz == HZ_CC3,
		      "%s: a call from the secondary: follows %u", levels[l].what, v.follows);
		CHECK(nfallback == 0, "%s: no fallback", levels[l].what);
		rig_end();
	}

	// Only another system on the air: never held, the fallback once
	script[0].sys = &other;
	memset(txs, 0, sizeof(txs));
	txs[0] = (tx_t){ .hz = HZ_CC1, .kind = TX_CC, .sys = &other, .call = -1 };
	txs[1] = (tx_t){ .hz = HZ_VA, .kind = TX_VOICE, .sys = &other, .call = -1 };
	ntx = 2;
	rig_begin(&cfg, 2000);
	air_run(12000, 2000, 250);
	{
		p25_follow_view_t v = view(&rig.fol);

		CHECK(v.state == P25_FOLLOW_HUNT && v.wrong_sys > 0 && v.follows == 0 && nfallback == 1 && tunes_to(HZ_VA) == 0 &&
		      rig.starts == 0, "another system: state %u wrong %u fallback %u", v.state, v.wrong_sys, nfallback);
	}
	rig_end();
}

static void testRegroup(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1 } };
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100,
				 .flags = P25_FOLLOW_SKIP_ENC, .ncc = 1, .cc = cc };
	p25_follow_t *f = &rig.fol;
	uint8_t b[12], add[12] = { 0, 0x90, 1, 2, 0, 99, 0, 98, 0, 100 };
	uint8_t cmd[12] = { 0x30, 0xA4, 0xE1, 1, 2, 0, 0, 0, 0, 100 };
	uint8_t update[12] = { 3, 0x90, 0x10, 9, 0, 99, 0x10, 10, 1, 2 };
	uint8_t air[P25_LDU_SYMS], raw[9] = { 0, 0x90, 0, 0, 1, 2, 0, 0, 9 };
	p25_rx_unit_t u = { .duid = P25_DUID_LDU1, .nac = NAC, .nsyms = P25_LDU_SYMS, .air = air };

	rig_begin(&cfg, 0);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(f, b, NAC, now_ms);
	mk_iden(b, P25_OP_IDEN_UP, 1, 0, 851006250, 50);
	p25_follow_tsbk(f, b, NAC, now_ms);
	add[0] = P25_TSBK_P;
	p25_follow_tsbk(f, add, NAC, now_ms);
	add[0] = 0;
	p25_follow_tsbk(f, add, NAC + 1, now_ms);
	p25_follow_tsbk(f, update, NAC, now_ms);
	CHECK(!f->supergroup && view(f).state == P25_FOLLOW_CONTROL, "protected and foreign regroup ignored");
	p25_follow_tsbk(f, add, NAC, now_ms);
	add[0] = 1;
	p25_follow_tsbk(f, add, NAC, now_ms);
	CHECK(!f->supergroup, "member deleted");
	add[0] = 0;
	p25_follow_tsbk(f, add, NAC, now_ms);
	add[9] = 101;
	p25_follow_tsbk(f, add, NAC, now_ms + 19000);
	now_ms += 20000;
	p25_follow_tsbk(f, update, NAC, now_ms);
	CHECK(!f->supergroup && view(f).state == P25_FOLLOW_CONTROL, "other member does not renew timer");
	add[9] = 100;
	p25_follow_tsbk(f, add, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, P25_SVC_PROTECTED, 0x1009, 258, 42);
	b[0] = 2;
	b[1] = 0x90;
	p25_follow_tsbk(f, b, NAC, now_ms);
	CHECK(view(f).enc_skip == 1, "protected supergroup grant skipped");
	p25_follow_tsbk(f, update, NAC, now_ms);
	CHECK(view(f).state == P25_FOLLOW_VOICE && view(f).tg == 258 && view(f).voice_hz == HZ_VA,
	      "second regroup update grant followed");
	retune(f);
	call_done(f);
	retune(f);
	cmd[2] = 0x61;
	p25_follow_tsbk(f, cmd, NAC, now_ms);
	cmd[2] = 2;
	p25_follow_tsbk(f, cmd, NAC, now_ms);
	CHECK(f->supergroup == 258, "stale cancellation ignored");
	cmd[2] = 1;
	p25_follow_tsbk(f, cmd, NAC, now_ms);
	CHECK(!f->supergroup, "matching sequence removed");
	cmd[2] = 0x61;
	p25_follow_tsbk(f, cmd, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 42);
	p25_follow_tsbk(f, b, NAC, now_ms);
	CHECK(!f->supergroup && view(f).tg == 100, "member grant cancels patch");
	retune(f);
	call_done(f);
	retune(f);
	cmd[2] = 0xE1;
	p25_follow_tsbk(f, cmd, NAC, now_ms);
	p25_follow_tsbk(f, b, NAC, now_ms);
	CHECK(view(f).tg == 100 && p25_follow_alias(f) == 258, "simulselect survives member grant");
	// Monitor encrypted calls without skipping to check the engine itself mutes them.
	cfg.flags = 0;
	rig.ecfg.rx_tgid = 100;
	rig.ecfg.rx_alias = p25_follow_alias(f);
	p25_engine_set(&rig.eng, &rig.ecfg);
	p25_engine_retuned(&rig.eng);
	retune(f);
	run_ms(f, 20);
	p25_unit_begin(air, u.nsyms, NAC, u.duid, P25_SS_UNKNOWN);
	for (unsigned i = 0; i < 3; i++) {
		raw[2] = i == 0 ? 0x40 : 0;
		raw[5] = i == 2 ? 3 : 2;
		p25_ldu_lc_put(air, raw);
		rig.eng.rx.rx.unit(&u, rig.eng.rx.rx.ctx);
		if (i == 0)
			CHECK(!rig.frames && !rig.starts, "protected late entry muted");
		if (i == 1)
			CHECK(rig.frames == 9 && rig.last_tg == 258 && rig.last_src == 9 && !view(f).wrong_call,
			      "supergroup link control opens selective squelch");
	}
	CHECK(rig.frames == 9 && view(f).wrong_call == 1, "unrelated group closes squelch");
	retune(f);
	p25_follow_tsbk(f, b, NAC, now_ms);
	CHECK(view(f).state == P25_FOLLOW_CONTROL, "immediate repeat of wrong grant suppressed");
	p25_follow_tsbk(f, b, NAC, now_ms + P25_FOLLOW_REJOIN_MS);
	CHECK(view(f).state == P25_FOLLOW_VOICE, "wrong grant suppression expires");
	rig_end();
}

static void testExplicitStatus(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = 0xABCDE, .sysid = 0x234, .nac = 0x123, .ncc = 1, .cc = cc, .unit_id = 0 };
	uint8_t unit[512], norm[12];
	uint8_t hdr[12] = { 0x37, 0x3D, 0, 7, 0x02, 0x34, 0x81, 0x3B, 0, 0, 0, 0 };
	// Synthetic payloads with precomputed, complemented MSB-first CRC-32 (seed zero).
	uint8_t data[12] = { 0xAB, 0xCD, 0xE0, 0x12, 0x34, 0x56, 0x78, 0x90, 0x81, 0x14, 0x04, 0xEB };
	uint8_t site[12] = { 0x02, 0x09, 0x12, 0x34, 0x56, 0x78, 0x90, 0, 0x7E, 0xC4, 0x8E, 0xB2 };
	p25_tsbk_t m;
	p25_rx_unit_t u = { .duid = P25_DUID_PDU, .nac = 0x123, .nsyms = p25_blocks_syms(2), .air = unit };

	p25_tsbk_seal(hdr);
	p25_unit_begin(unit, u.nsyms, u.nac, u.duid, P25_SS_UNKNOWN);
	p25_block_put(unit, 0, hdr);
	p25_block_put(unit, 1, data);
	CHECK(p25_mbt_status(&u, norm) && p25_tsbk_parse(norm, &m), "explicit network status");
	CHECK(m.kind == P25_TSBK_NET && m.u.net.wacn == 0xABCDE && m.u.net.sysid == 0x234 &&
	      m.u.net.ch == 0x1234 && m.u.net.ssc == 0x90, "explicit network fields");
	now_ms = 1000;
	ntunes = nsends = 0;
	p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
	retune(&f);
	p25_follow_unit(&f, &u, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).wacn == 0xABCDE && view(&f).sysid == 0x234,
	      "explicit identity acquires control with configured WACN");
	CHECK(nsends == 0 && view(&f).reg_tx == 0 && view(&f).aff_tx == 0,
	      "explicit identity remains receive only with ID zero");

	u.nsyms--;
	CHECK(!p25_mbt_status(&u, norm), "truncated explicit packet");
	u.nsyms++;
	data[0] ^= 1;
	p25_block_put(unit, 1, data);
	CHECK(!p25_mbt_status(&u, norm), "bad packet CRC rejected");
	data[0] ^= 1;
	p25_block_put(unit, 1, data);
	hdr[10] ^= 1;
	p25_block_put(unit, 0, hdr);
	CHECK(!p25_mbt_status(&u, norm), "bad header CRC rejected");

	hdr[7] = 0x3A;
	p25_tsbk_seal(hdr);
	p25_block_put(unit, 0, hdr);
	p25_block_put(unit, 1, site);
	CHECK(p25_mbt_status(&u, norm) && p25_tsbk_parse(norm, &m), "explicit RFSS status");
	CHECK(m.kind == P25_TSBK_RFSS && m.u.site.rfss == 2 && m.u.site.site == 9 && m.u.site.sysid == 0x234 &&
	      m.u.site.ch == 0x1234 && m.u.site.ssc == 0x90, "explicit site fields");
	p25_follow_unit(&f, &u, now_ms);
	CHECK(view(&f).rfss == 2 && view(&f).site == 9, "explicit site reaches follower");

	hdr[2] = 0x90;
	p25_tsbk_seal(hdr);
	p25_block_put(unit, 0, hdr);
	CHECK(!p25_mbt_status(&u, norm), "vendor packet not interpreted as standard");
	hdr[7] = 2;
	p25_tsbk_seal(hdr);
	p25_block_put(unit, 0, hdr);
	CHECK(p25_mbt_status(&u, norm) && norm[1] == 0x90 && norm[3] == site[0] && norm[4] == site[1] &&
	      norm[5] == site[4] && norm[6] == site[5] && norm[7] == hdr[3], "explicit regroup grant fields");
	hdr[7] = P25_OP_RFSS_STS_BCST;
	hdr[2] = 0;
	hdr[6] = 0x82;
	p25_tsbk_seal(hdr);
	p25_block_put(unit, 0, hdr);
	CHECK(!p25_mbt_status(&u, norm), "unsupported block count rejected");
	hdr[6] = 0x81;
	hdr[0] &= (uint8_t)~0x20;
	p25_tsbk_seal(hdr);
	p25_block_put(unit, 0, hdr);
	CHECK(!p25_mbt_status(&u, norm), "inbound packet rejected");
}

// System ID $00A is blocked as the WACNs $BEE00..$BEEFF are, under any WACN: named by the network status broadcast in
// either form, by the RFSS status broadcast of the control channel held, by voice channel link control (LCO 35, 36,
// 41) or by the programming. An adjacent site's status naming it blocks nothing here
static void testSysidBlocked(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = P25_FOLLOW_WACN_ANY, .sysid = P25_FOLLOW_SYSID_ANY, .nac = NAC,
				 .flags = P25_FOLLOW_TX, .unit_id = OUR_UNIT, .talk_group = 100, .ncc = 1, .cc = cc,
				 .iden_set = 1u << 1, .iden = iden };
	uint8_t b[P25_TSBK_BYTES];
	p25_follow_view_t v;
	unsigned n;

	CHECK(p25_sysid_no_tx(0x00A) && !p25_sysid_no_tx(0x009) && !p25_sysid_no_tx(0x00B) && !p25_sysid_no_tx(SYSID) &&
	      !p25_sysid_no_tx(0x10A), "blocked system IDs");

	// Registered on an ordinary system; an adjacent site naming $00A changes nothing, the RFSS status of the control
	// channel held naming it blocks, a request in hand dropped
	ntunes = nsends = 0;
	now_ms = 300000;
	cc_wacn = WACN;
	cc_alive = true;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	site_ident_w(&f, WACN, 3);
	run_ms(&f, 300);
	answer_reg(&f, P25_RV_ACCEPT);
	run_ms(&f, 200);
	answer_aff(&f, P25_RV_ACCEPT, 100);
	CHECK(view(&f).reg == P25_REG_READY && nsends == 2, "ready (%u)", nsends);
	mk_rfss(b, P25_TSBK_ADJ, P25_SYSID_NO_TX, 4, 0x1010);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).reg == P25_REG_READY, "adjacent site, system $00A: not blocked");
	p25_follow_ptt(&f, true, now_ms);
	hold_request(&f);
	n = nsends;
	mk_rfss(b, P25_TSBK_RFSS, P25_SYSID_NO_TX, 3, 0x1004);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	run_ms(&f, 5000);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && v.req == P25_REQ_IDLE && nsends == n &&
	      p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED, "RFSS status, system $00A: blocked (reg %u, %u sent)",
	      v.reg, nsends - n);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// The network status broadcast names $00A under an ordinary WACN: nothing goes out
	nsends = 0;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	mk_net(b, WACN, P25_SYSID_NO_TX);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 5000);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && nsends == 0, "network status, system $00A: silent (reg %u, %u sent)", v.reg, nsends);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// ... and its extended form
	cc_alive = false;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	retune(&f);
	pdu_net_sys(&f, WACN, P25_SYSID_NO_TX, false);
	p25_follow_ptt(&f, true, now_ms);
	run_ms(&f, 3000);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && nsends == 0, "extended, system $00A: silent (reg %u, %u sent)", v.reg, nsends);
	p25_follow_ptt(&f, false, now_ms);
	p25_follow_end(&f);

	// The system programmed as $00A: blocked from the start
	cfg.sysid = P25_SYSID_NO_TX;
	p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
	v = view(&f);
	CHECK(v.reg == P25_REG_BLOCKED && p25_follow_can_talk(&v, cfg.flags) == P25_TALK_BLOCKED, "programmed $00A: blocked");
	p25_follow_end(&f);
	cfg.sysid = P25_FOLLOW_SYSID_ANY;

	// A voice channel's link control: the RFSS status (LCO 35) and the explicit network status (LCO 41) naming $00A
	for (unsigned k = 0; k < 2; k++) {
		static const uint8_t lcs[2][P25_LC_BYTES] = {
			{ 0x40 | 35, 0x01, 0x00, 0x0A, 0x01, 0x03, 0x10, 0x04, 0x70 },
			{ 0x40 | 41, 0xA4, 0xC2, 0x10, 0x0A, 0x10, 0x04, 0x10, 0x04 } };

		nsends = 0;
		now_ms += 60000;
		cc_wacn = WACN;
		cc_alive = true;
		p25_follow_begin(&f, &cfg, &ahooks, NULL, now_ms);
		retune(&f);
		site_ident_w(&f, WACN, 3);
		run_ms(&f, 300);
		answer_reg(&f, P25_RV_ACCEPT);
		run_ms(&f, 200);
		answer_aff(&f, P25_RV_ACCEPT, 100);
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4444);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		retune(&f);
		CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).reg == P25_REG_READY, "%u: following, ready", k);
		lc_put(&f, P25_DUID_LDU1, lcs[k]);
		CHECK(view(&f).reg == P25_REG_BLOCKED, "%u: LCO %u, system $00A: blocked (reg %u)", k, lcs[k][0] & 0x3Fu,
		      view(&f).reg);
		if (tune_pending)
			retune(&f);
		p25_follow_ptt(&f, true, now_ms);
		run_ms(&f, 5000);
		CHECK(nsends == 2, "%u: silent (%u)", k, nsends);
		p25_follow_ptt(&f, false, now_ms);
		p25_follow_end(&f);
	}
	cc_alive = false;
}

// A system with more control channels than one list holds (cfg.cc_more): 20 as 8, 8 and 4, tried in order, list after
// list. Only the one at alive answers
#define LIST_MAX	8
#define LIST_ALL	20
#define LIST_HZ(i)	(860000000u + (i) * 12500u)
static p25_follow_cc_t list_cc[LIST_MAX];
static p25_follow_cfg_t list_cfg;
static unsigned list_loads;

static void list_fill(uint8_t from)
{
	list_cfg.cc_list = from;
	list_cfg.ncc = from + LIST_MAX > LIST_ALL ? LIST_ALL - from : LIST_MAX;
	for (uint8_t i = 0; i < list_cfg.ncc; i++)
		list_cc[i] = (p25_follow_cc_t){ .hz = LIST_HZ(from + i), .site = (uint8_t)((from + i) / 4) };
}

static void list_next(void *ctx)
{
	(void)ctx;
	list_loads++;
	list_fill(list_cfg.cc_list + LIST_MAX >= LIST_ALL ? 0 : (uint8_t)(list_cfg.cc_list + LIST_MAX));
}

// Until the state is st, at most max_ms: the time taken. A control channel at alive (0 none) sends its identity
static uint32_t list_run(p25_follow_t *f, uint8_t st, uint32_t alive, uint32_t max_ms)
{
	uint8_t b[P25_TSBK_BYTES];
	uint32_t t0 = now_ms;

	mk_net(b, WACN, SYSID);
	while (view(f).state != st && now_ms - t0 < max_ms) {
		run_ms(f, 50);
		if (!f->tuning && alive && view(f).cc_hz == alive)
			p25_follow_tsbk(f, b, NAC, now_ms);
	}
	return now_ms - t0;
}

static void testManyControl(void)
{
	static p25_follow_t f;
	p25_follow_hooks_t h = fhooks;
	unsigned n;
	uint32_t ms;

	h.next_list = list_next;
	list_cfg = (p25_follow_cfg_t){ .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .cc = list_cc, .cc_more = true };
	cc_alive = false;
	for (unsigned k = 0; k < LIST_ALL; k++) {
		list_fill(0);
		ntunes = list_loads = 0;
		p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
		ms = list_run(&f, P25_FOLLOW_CONTROL, LIST_HZ(k), 60000);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc_hz == LIST_HZ(k), "channel %u found: state %u", k, view(&f).state);
		CHECK(view(&f).cc == k % LIST_MAX && list_cfg.cc_list == k / LIST_MAX * LIST_MAX && list_loads == k / LIST_MAX,
		      "channel %u: cc %u list %u, %u loads", k, view(&f).cc, list_cfg.cc_list, list_loads);
		CHECK(ntunes == k + 1 && ms < (k + 1) * (P25_FOLLOW_DWELL_MS + 100) + 200, "channel %u: %u tunes, %u ms", k, ntunes, ms);
	}
	// Held on the last, lost: its own list from that one on, the wait on the first, then the first lists to channel 10
	n = ntunes;
	list_run(&f, P25_FOLLOW_HUNT, 0, 10000);
	CHECK(ntunes == n + 1 && tunes[n].hz == LIST_HZ(19), "lost: from the last good one, %u", tunes[n].hz);
	list_run(&f, P25_FOLLOW_CONTROL, LIST_HZ(10), 60000);
	CHECK(view(&f).cc_hz == LIST_HZ(10) && tunes[n + 4].hz == LIST_HZ(0) && ntunes == n + 4 + 1 + 11, "another site found: %u tunes",
	      ntunes - n);
	// Lost again, nothing answers: the rest of the lists and the wait, then passes over the whole system, no index of
	// one list used in another
	n = ntunes;
	list_loads = 0;
	list_run(&f, P25_FOLLOW_HUNT, 0, 10000);
	run_ms(&f, 12 * P25_FOLLOW_DWELL_MS + 500);
	CHECK(ntunes == n + 12 + 1 && list_loads == 2 && tunes[n].hz == LIST_HZ(10) && tunes[n + 12].hz == LIST_HZ(0),
	      "its list and the last: %u tunes, %u loads, waits on %u", ntunes - n, list_loads, tunes[ntunes - 1].hz);
	run_ms(&f, P25_FOLLOW_BACKOFF_MS - 700);
	CHECK(ntunes == n + 13, "waiting");
	n = ntunes;
	run_ms(&f, 700);
	CHECK(ntunes == n + 1 && tunes[n].hz == LIST_HZ(0), "the next pass");
	run_ms(&f, LIST_ALL * P25_FOLLOW_DWELL_MS + 500);
	CHECK(ntunes == n + LIST_ALL + 1 && list_loads == 5, "a pass is the whole system: %u tunes, %u loads", ntunes - n, list_loads);
	for (unsigned k = 0; k < LIST_ALL; k++)
		CHECK(tunes[n + k].hz == LIST_HZ(k), "pass: channel %u is %u", k, tunes[n + k].hz);
	// The waits double from pass to pass over the lists
	run_ms(&f, 2 * P25_FOLLOW_BACKOFF_MS + 500);
	CHECK(ntunes > n + LIST_ALL + 1 && tunes[n + LIST_ALL + 1].at - tunes[n + LIST_ALL].at == 2 * P25_FOLLOW_BACKOFF_MS,
	      "the second wait is longer: %u ms", tunes[n + LIST_ALL + 1].at - tunes[n + LIST_ALL].at);
	p25_follow_end(&f);
}

// The tunes hook: a control channel the receiver can't tune to is passed over, also as the one to wait on, and a grant
// there is refused, the control channel kept
static bool h_tunes(uint32_t hz) { return hz != HZ_CC1 && hz != HZ_VA; }
static bool h_tunes_18(uint32_t hz) { return hz == LIST_HZ(18); }
static bool h_tunes_none(uint32_t hz) { (void)hz; return false; }

static void list_next_same(void *ctx)
{
	(void)ctx;
	list_cfg.cc_list = !list_cfg.cc_list;
}

static void testUntunable(void)
{
	static const p25_follow_cc_t by_number[] = { { .chan = 0x3004 } };
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1 }, { .hz = HZ_CC2 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .ncc = 2, .cc = cc,
				 .iden_set = 1u << 1, .iden = iden };
	p25_tsbk_t g = { .kind = P25_TSBK_GRANT, .opcode = P25_OP_GRP_V_GRANT, .last = true,
			 .u.grant = { .has_svc = true, .ch = 0x100A, .tg = 100, .src = 77 } };
	p25_follow_hooks_t h = fhooks;
	uint8_t b[P25_TSBK_BYTES];

	h.tunes = h_tunes;
	cc_alive = false;
	ntunes = 0;
	p25_follow_begin(&f, &cfg, &h, NULL, now_ms);
	run_ms(&f, P25_FOLLOW_DWELL_MS + 200);
	CHECK(ntunes == 2 && tunes[0].hz == HZ_CC2 && tunes[1].hz == HZ_CC2 && view(&f).state == P25_FOLLOW_HUNT,
	      "the pass and the wait: %u tunes", ntunes);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc == 1 && view(&f).cc_hz == HZ_CC2, "found while waiting");
	p25_tsbk_make(&g, b);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).refused == P25_REFUSE_NO_TUNE && view(&f).refused_tg == 100 &&
	      view(&f).follows == 0 && ntunes == 2, "the grant refused");
	// A neighbor there is not learned, so it takes no other's place
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 4, 0x100A);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).learned == 0, "a neighbor off the bands");
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 5, 0x1010);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).learned == 1, "one in them");
	// Neighbors heard before their identifier, which then puts them off the bands: a usable one takes a place of theirs
	for (uint16_t ch = 0x200A; f.nlearn < P25_FOLLOW_LEARN; ch += 0x1000) {
		mk_rfss(b, P25_TSBK_ADJ, SYSID, 6, ch);
		p25_follow_tsbk(&f, b, NAC, now_ms);
	}
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 7, 0x1020);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(f.learn[1] == 0x200A && f.learn[P25_FOLLOW_LEARN - 1] != 0x1020, "full");
	mk_iden(b, P25_OP_IDEN_UP, 2, 0, 851006250u, 50);	// channel 0x200A is HZ_VA
	p25_follow_tsbk(&f, b, NAC, now_ms);
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 7, 0x1020);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(f.learn[1] == 0x1020 && f.nlearn == P25_FOLLOW_LEARN, "its place taken: %x", f.learn[1]);
	p25_follow_end(&f);

	// The grant that answers our request
	h.send = h_send;
	cfg.flags = P25_FOLLOW_TX | P25_FOLLOW_NO_REG;
	cfg.unit_id = OUR_UNIT;
	ntunes = nsends = 0;
	p25_follow_begin(&f, &cfg, &h, NULL, now_ms);
	retune(&f);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	cc_alive = true;
	run_ms(&f, 300);
	p25_follow_ptt(&f, true, now_ms);
	CHECK(view(&f).req == P25_REQ_WAIT, "asked: %u", view(&f).req);
	run_ms(&f, 300);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, OUR_UNIT);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).req == P25_REQ_NO_CHAN && view(&f).state == P25_FOLLOW_CONTROL && ntunes == 1,
	      "our grant refused: %u, %u tunes", view(&f).req, ntunes);
	p25_follow_end(&f);

	// A list with a frequency: the channel's own is never tried, the wait is on what answered
	static const p25_follow_cc_t known[] = { { .chan = 0x3004, .tx_hz = 806025000u }, { .hz = LIST_HZ(0) } };
	list_cfg = (p25_follow_cfg_t){ .wacn = WACN, .sysid = SYSID, .nac = NAC, .flags = P25_FOLLOW_TX, .unit_id = OUR_UNIT,
				       .talk_group = 100, .ncc = 2, .cc = known, .home_hz = HZ_CC2 };
	cc_alive = false;
	ntunes = 0;
	p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
	retune(&f);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc == 1, "the second answers");
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + P25_FOLLOW_DWELL_MS + 200);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && ntunes == 3 && tunes[2].hz == LIST_HZ(0), "waits on it: %u", ntunes);
	p25_follow_end(&f);
	// By number alone: found on the channel's own, where the programmed inbound frequency holds
	list_cfg.ncc = 1;
	nsends = 0;
	p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
	retune(&f);
	p25_tsbk_t net = { .kind = P25_TSBK_NET, .last = true, .u.net = { .lra = 1, .wacn = WACN, .sysid = SYSID, .ch = 0x3004 } };
	p25_tsbk_make(&net, b);
	for (int k = 0; k < 40; k++) {
		p25_follow_tsbk(&f, b, NAC, now_ms);
		run_ms(&f, 100);
	}
	CHECK(view(&f).cc == 0xFF && nsends >= 1 && sends[0].hz == 806025000u, "its inbound frequency: %u sent", nsends);
	p25_follow_end(&f);

	// Several lists by channel number alone, no identifier: nothing to tune, so the receiver is on the channel's own
	// frequency and the system is found there
	h.next_list = list_next_same;
	list_cfg = (p25_follow_cfg_t){ .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .ncc = 1, .cc = by_number,
				       .cc_more = true, .home_hz = HZ_CC2 };
	ntunes = 0;
	p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
	run_ms(&f, 300);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc == 0xFF && ntunes == 1 && tunes[0].hz == HZ_CC2,
	      "found by number alone: %u", view(&f).state);
	// After a call the receiver goes back there
	mk_iden(b, P25_OP_IDEN_UP, 4, 0, 851006250u, 50);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x4010, 100, 77);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && ntunes == 2, "a call");
	run_ms(&f, P25_FOLLOW_VOICE_LOST_MS + 200);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && ntunes == 3 && tunes[2].hz == HZ_CC2, "back: %u", view(&f).state);
	// Lost with a neighbor learned: tried first, and waited on
	cc_alive = false;
	mk_rfss(b, P25_TSBK_ADJ, SYSID, 5, 0x4020);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).learned == 1, "a neighbor");
	run_ms(&f, P25_FOLLOW_CC_LOST_MS + 100);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && ntunes == 4 && tunes[3].hz == HZ_CC2, "its own first");
	run_ms(&f, 3 * P25_FOLLOW_DWELL_MS + 300);	// (the neighbor once per list)
	CHECK(tunes[4].hz == 851006250u + 0x20 * 6250u && tunes[ntunes - 1].hz == HZ_CC2, "then the neighbor, then the wait: %u",
	      ntunes);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc == 0xFF, "found again");
	// Another system there: the search goes on from the lists
	ntunes = 0;
	mk_net(b, WACN, SYSID + 1);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	run_ms(&f, 3 * P25_FOLLOW_DWELL_MS + 300);
	CHECK(view(&f).wrong_sys == 1 && ntunes >= 2, "another system there: %u tunes", ntunes);
	for (unsigned k = 0; k < ntunes; k++)
		CHECK(tunes[k].hz == 851006250u + 0x20 * 6250u, "not its own again: %u", tunes[k].hz);
	p25_follow_end(&f);

	// Several lists, only one channel of the last in the bands: the wait is on it, in its own list
	h.tunes = h_tunes_18;
	h.next_list = list_next;
	list_cfg = (p25_follow_cfg_t){ .wacn = WACN, .sysid = SYSID, .nac = NAC, .talk_group = 100, .cc = list_cc, .cc_more = true };
	cc_alive = false;
	list_fill(0);
	ntunes = 0;
	p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
	run_ms(&f, P25_FOLLOW_DWELL_MS + 300);
	CHECK(ntunes == 2 && tunes[0].hz == LIST_HZ(18) && tunes[1].hz == LIST_HZ(18) && list_cfg.cc_list == 18 / LIST_MAX * LIST_MAX,
	      "waiting after the pass: %u tunes, list %u", ntunes, list_cfg.cc_list);
	mk_net(b, WACN, SYSID);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).cc == 18 % LIST_MAX, "found in the wait");
	p25_follow_end(&f);

	// None in any list and no frequency of its own: one look through the lists, then a wait that hears nothing
	h.tunes = h_tunes_none;
	list_fill(0);
	ntunes = list_loads = 0;
	p25_follow_begin(&f, &list_cfg, &h, NULL, now_ms);
	run_ms(&f, 1000);
	CHECK(ntunes == 0 && list_loads <= 6 && view(&f).state == P25_FOLLOW_HUNT, "%u loads", list_loads);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_HUNT && view(&f).blocks == 0, "heard on another channel");
	p25_follow_end(&f);
}

// Follower cases from review: a stale address on a fresh grant's channel, the hold across a channel given to another
// group, a patch learned before the first network broadcast, PTT inside a two-way patch, system calls (TIA-102.AABD-B
// 7.8.3: every radio follows talk group 0xFFFF)
// An LDU1 naming tg: on air the unit reaches the follower before its link control (p25_call.c on_unit)
static void lc_call(p25_follow_t *f, uint16_t tg)
{
	p25_call_t c = { .nac = NAC, .have_lc = true, .lc = { .lcf = P25_LCF_GROUP, .tgid = tg, .src = 1 } };

	unit_duid(f, P25_DUID_LDU1);
	p25_follow_call(f, &c, now_ms);
}

static void testFollowReview(void)
{
	static const p25_follow_cc_t cc[] = { { .hz = HZ_CC1, .chan = 0x1004, .site = 3 } };
	static const p25_follow_iden_t iden[P25_FOLLOW_IDENS] = {
		[1] = { .base_hz = 851006250u, .spacing_hz = 6250, .tx_off_hz = -45000000 } };
	static const uint16_t groups[] = { 200 };
	static p25_follow_t f;
	p25_follow_cfg_t cfg = { .wacn = WACN, .sysid = SYSID, .nac = NAC, .unit_id = OUR_UNIT, .talk_group = 100,
				 .ncc = 1, .cc = cc, .iden_set = 1u << 1, .iden = iden,
				 .groups = groups, .ngroups = 1 };
	uint8_t b[P25_TSBK_BYTES];
	unsigned wrong;

	// A fresh grant whose channel still carries the last call's address: left as a wrong call, and the call's next
	// grant joins it again (the start isn't lost for the skip time)
	ntunes = nsends = 0;
	now_ms = 3000;
	cc_alive = true;
	p25_follow_begin(&f, &cfg, &fhooks, NULL, now_ms);
	retune(&f);
	site_ident(&f, 3);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4321);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	run_ms(&f, 20);
	lc_call(&f, 300);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && view(&f).wrong_call == 1, "stale address: left");
	retune(&f);
	run_ms(&f, 300);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 100, "stale address: the next grant joins again");
	retune(&f);
	call_done(&f);
	retune(&f);
	run_ms(&f, 2000);

	// The same with the unit and its link control read a millisecond apart, and with an LDU2 heard first: still a
	// stale address, so the next grant joins again
	for (unsigned k = 0; k < 2; k++) {
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 100, 4321);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		retune(&f);
		run_ms(&f, 20);
		if (k == 1) {
			unit_duid(&f, P25_DUID_LDU2);
			run_ms(&f, 20);
		}
		p25_call_t c = { .nac = NAC, .have_lc = true, .lc = { .lcf = P25_LCF_GROUP, .tgid = 300, .src = 1 } };
		unit_duid(&f, P25_DUID_LDU1);
		p25_follow_call(&f, &c, now_ms + 1);
		CHECK(view(&f).state == P25_FOLLOW_CONTROL, "stale address %u: left", k);
		retune(&f);
		run_ms(&f, 300);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 100, "stale address %u: the next grant joins", k);
		retune(&f);
		call_done(&f);
		retune(&f);
		run_ms(&f, 2000);
	}

	// The hold: voice heard, an over's end, then the site gives the channel to another followed group. The hold
	// stands, so the reply is heard and the other group waits
	cfg.hold_ms = 3000;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100B, 100, 4321);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	retune(&f);
	run_ms(&f, 10);
	lc_call(&f, 100);	// our voice, with its link control
	run_ms(&f, 100);
	unit_duid(&f, P25_DUID_TDU);
	run_ms(&f, 100);
	lc_call(&f, 200);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL && f.hold_tg == 100, "channel given away after an over: held %u",
	      f.hold_tg);
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100C, 200, 5555);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_CONTROL, "held: the other group waits");
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100D, 100, 6666);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 100, "held: the reply followed");
	retune(&f);
	call_done(&f);
	retune(&f);
	cfg.hold_ms = 0;
	run_ms(&f, 3500);

	// System calls: followed on a selected group, kept on a channel that names them, no hold for them
	cfg.hold_ms = 3000;
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100E, P25_TGID_EVERYONE, 7777);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == P25_TGID_EVERYONE, "system call followed");
	retune(&f);
	call_done(&f);
	retune(&f);
	mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x1009, 200, 8888);
	p25_follow_tsbk(&f, b, NAC, now_ms);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).tg == 200, "no hold after a system call");
	retune(&f);
	wrong = view(&f).wrong_call;
	lc_call(&f, P25_TGID_EVERYONE);
	CHECK(view(&f).state == P25_FOLLOW_VOICE && view(&f).wrong_call == wrong, "a system call inside a call: kept");
	call_done(&f);
	retune(&f);
	cfg.hold_ms = 0;
	p25_follow_end(&f);

	// A patch learned before the first network broadcast (system and WACN any) survives it
	{
		uint8_t cmd[12] = { 0x30, 0xA4, 0x61, 1, 2, 0, 0, 0, 0, 100 };
		p25_follow_cfg_t any = cfg;

		any.wacn = 0xFFFFFFFFu;
		any.sysid = 0xFFFFu;
		now_ms = 3000;
		p25_follow_begin(&f, &any, &fhooks, NULL, now_ms);
		retune(&f);
		p25_follow_tsbk(&f, cmd, NAC, now_ms);
		CHECK(f.supergroup == 258, "patch learned");
		site_ident(&f, 3);
		CHECK(f.supergroup == 258, "patch kept past the first network broadcast");
		mk_net(b, WACN + 1, SYSID);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		CHECK(!f.supergroup, "another network: patch cleared");
		p25_follow_end(&f);
	}

	// PTT on a group in a two-way patch: the site grants the supergroup to us
	{
		uint8_t cmd[12] = { 0x30, 0xA4, 0x61, 1, 2, 0, 0, 0, 0, 100 };
		p25_follow_cfg_t tx = cfg;
		p25_follow_view_t v;

		tx.flags = P25_FOLLOW_TX;
		tx.groups = NULL;
		tx.ngroups = 0;
		ntunes = nsends = 0;
		now_ms = 5000;
		p25_follow_begin(&f, &tx, &ahooks, NULL, now_ms);
		retune(&f);
		site_ident(&f, 3);
		run_ms(&f, 300);
		answer_reg(&f, P25_RV_ACCEPT);
		run_ms(&f, 200);
		answer_aff(&f, P25_RV_ACCEPT, 100);
		CHECK(view(&f).reg == P25_REG_READY, "patch PTT: ready");
		p25_follow_tsbk(&f, cmd, NAC, now_ms);
		CHECK(f.supergroup == 258, "patch PTT: patched");
		p25_follow_ptt(&f, true, now_ms);
		run_ms(&f, 200);
		CHECK(last_isp().opcode == P25_ISP_GRP_V_REQ && view(&f).req == P25_REQ_WAIT, "patch PTT: request");
		mk_grant(b, P25_OP_GRP_V_GRANT, 0, 0x100A, 258, OUR_UNIT);
		p25_follow_tsbk(&f, b, NAC, now_ms);
		v = view(&f);
		CHECK(v.req == P25_REQ_TALK && v.state == P25_FOLLOW_VOICE && v.talk_hz == HZ_VA_IN,
		      "patch PTT: the supergroup's grant is ours (req %u)", v.req);
		p25_follow_end(&f);
	}
}

int main(void)
{
	pulse_init();
	testExplicitStatus();
	testLayouts();
	testInbound();
	testExtFunction();
	testBlocks();
	testChannels();
	testFollowHand();
	testFollowRxList();
	testRegroup();
	testFollowPhase2();
	testFollowOptions();
	testManyControl();
	testUntunable();
	testAccess();
	testAccessEarlyAnswers();
	testAcceptBadCrc();
	testInhibit();
	testFollowReview();
	testWacnBlocked();
	testWacnExtended();
	testWacnLinkControl();
	testWacnNeighbor();
	testSysidBlocked();
	testFuzz();
	testAirSystem();
	testAirLoss();
	printf("p25TrunkTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
