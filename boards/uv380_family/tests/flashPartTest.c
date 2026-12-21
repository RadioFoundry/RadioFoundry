// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UV380 family's data flash parts (flash_uvf.h) through the shared check (spi_flash_part.h): both 16 MB parts
// start, anything else is a flash failure (#1701)
#include <stdio.h>
#include "spi_flash/spi_flash_part.h"
#include "flash_uvf.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static bool uvf_ok(uint16_t id)
{
	return spi_flash_part_ok(id, UVF_FLASH_DEVICE, 0xFFFFu, UVF_FLASH_DEVICE_ALT);
}

int main(void)
{
	CHECK(uvf_ok(0x4018u));			// W25Q128
	CHECK(uvf_ok(0x2018u));			// PY25Q128HA, JEDEC 85 20 18
	static const uint16_t bad[] = { 0x0000u, 0xFFFFu, 0x0018u, 0x6018u, 0x4017u, 0x2017u, 0x4019u };
	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		CHECK(!uvf_ok(bad[i]));
	}
	// a board with no second part: alt 0 adds none, even for id 0
	CHECK(spi_flash_part_ok(0x4014u, 0x4000u, 0xFF00u, 0u));
	CHECK(!spi_flash_part_ok(0x0000u, 0x4000u, 0xFF00u, 0u));
	// a board that accepts any part (mask 0)
	CHECK(spi_flash_part_ok(0x1234u, 0u, 0u, 0u));
	printf("flashPartTest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
