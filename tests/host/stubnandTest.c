// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stubs' SPI NAND reader (stub/common/stubnand.c) against a simulated chip at the pin level: single and dual reads,
// 2 KB and 4 KB pages, the GigaDevice cache read address, reads across pages, and a chip that doesn't answer.
#include <stdio.h>
#include <string.h>
#include "stubnand_sim.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL %s\n", msg); fails++; } } while (0)

static uint8_t buf[12000];

static bool same(uint32_t addr, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (buf[i] != stubnand_sim_byte(addr + i)) {
			return false;
		}
	}
	return true;
}

static void one(uint32_t page, bool gd, uint8_t flags, const char *what)
{
	char msg[160];
	stubnand_sim_reset(page, gd, gd ? 0xC8u : 0x98u);
	stubnand_cfg_t c = { { 0x25, 0x4F, 0x1A, 0x18 }, flags, 512 };
	snprintf(msg, sizeof msg, "%s: the ID answers", what);
	uint8_t id[3];
	CHECK(stubnand_init(&c, id), msg);
	snprintf(msg, sizeof msg, "%s: the ID is maker, device", what);
	CHECK(id[0] == (gd ? 0xC8u : 0x98u) && id[1] == (uint8_t)(id[0] + 1u) && id[2] == 0, msg);
	// A read that starts mid-page and crosses two page ends
	uint32_t addr = 7u * page + 100u, n = 2u * page + 37u;
	memset(buf, 0, sizeof buf);
	snprintf(msg, sizeof msg, "%s: a read across pages", what);
	CHECK(stubnand_read(addr, buf, n) && same(addr, n), msg);
	snprintf(msg, sizeof msg, "%s: one page load a page touched (%u)", what, stubnand_sim_stats.page_reads);
	CHECK(stubnand_sim_stats.page_reads == 3u, msg);
	// High in a 512 MB chip
	addr = 2040u * 64u * page;
	snprintf(msg, sizeof msg, "%s: a page near the end", what);
	CHECK(stubnand_read(addr, buf, 64) && same(addr, 64), msg);
}

// Only the maker's own "more errors than it corrects" value counts, once a page load; the data comes as the chip sends it
static void ecc(bool gd, uint8_t status, unsigned want, const char *what)
{
	stubnand_sim_reset(2048, gd, gd ? 0xC8u : 0x98u);
	stubnand_cfg_t c = { { 0x25, 0x4F, 0x1A, 0x18 }, STUBNAND_DUAL, 512 };
	uint8_t id[3];
	CHECK(stubnand_init(&c, id), what);
	stubnand_sim_bad_page(5, status);
	stubnand_bad_pages = 0;
	CHECK(stubnand_read(4u * 2048u, buf, 4096) && same(4u * 2048u, 4096) && stubnand_bad_pages == want, what);
	CHECK(stubnand_read(6u * 2048u, buf, 2048) && stubnand_bad_pages == want, what);
}

int main(void)
{
	ecc(false, 0x20, 1, "ECC failed is counted");
	ecc(false, 0x10, 0, "corrected bits are not");
	ecc(false, 0x30, 0, "nor corrected bits at the threshold");
	ecc(true, 0x70, 1, "GigaDevice: ECC failed is counted");
	ecc(true, 0x20, 0, "GigaDevice: corrected bits are not");

	one(2048, false, 0, "2 KB single");
	one(2048, true, STUBNAND_DUAL, "2 KB dual, GigaDevice");
	one(4096, false, STUBNAND_PAGE_4K, "4 KB single");
	one(4096, false, STUBNAND_PAGE_4K | STUBNAND_DUAL, "4 KB dual");

	stubnand_sim_reset(4096, false, 0xFFu);
	stubnand_cfg_t c = { { 0x25, 0x4F, 0x1A, 0x18 }, STUBNAND_PAGE_4K, 512 };
	uint8_t id[3];
	CHECK(!stubnand_init(&c, id), "no chip: init fails");

	uint8_t rec[8] = { 0x25, 0x4F, 0x1A, 0x18, STUBNAND_PAGE_4K, 0, 0x02, 0x00 };
	stubnand_cfg_t d;
	CHECK(stubnand_parse(rec, 8u, &d) && d.mb == 512 && d.flags == STUBNAND_PAGE_4K && d.pin[1] == 0x4F,
	      "a record decodes");
	CHECK(!stubnand_parse(rec, 3u, &d), "a port past the target's is refused");

	printf("stubnandTest: %s\n", fails ? "FAILED" : "all passed");
	return fails != 0;
}
