// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 vocoder: the radio's own stock AMBE+2 codec, run from flash (platform/stm32f4/hrc/vocoder.c). The V02.02.023
// build (hardware-dm1702.md 8.2, 15.16; codec map dm1702-v020223) has the entry offsets, init sequence and state sizes of
// the other STM32F4 hosts' builds.
//
// The flashing tools merge it into every image (the vendor update pads each image over the codec's flash, memory.ld):
// the table window, moved as one block, at the start of sector 10 (0x080C0000 plus the stock address modulo 16), the
// code at 0x080E6000 and the descriptor at 0x080F6000 (board.mk CODEC_DESC_ADDR), every address between them
// rewritten (codecmap.move_window). The values below pin what the merge writes (tools/rfoundry/rfoundry/stockfw.py,
// "placed"). None of it is part of this repository or a release. Without a valid descriptor and codec, present() is
// false: DMR receive runs and plays silence, and the core refuses DMR transmit.
#include "config.h"

#if CONFIG_DMR	// the whole file: DMR only
#include "hrc/vocoder.h"

#define CODEC_FLASH_LO		0x080C0000u	// sectors 10-11 up to the descriptor: the flash memory.ld leaves to the codec
#define CODEC_CODE		0x080E6000u
#define CODEC_ID		"dm1702-v020223-s10"	// stockfw.py DM1702_CODEC

// Not used: encode ECC +0x4E8 and FEC decode +0xB54. The air frame FEC is ours (core/dmr/ambe)
#define ENTRIES { .encode = 0x130, .decode = 0x5D8, .enc_init = 0x284, .fec_init = 0x4CC, .dec_init = 0x6D0, \
		  .enc_params = 0x848, .enc_set = 0x1C0, .dec_set = 0x688 }

// V02.02.023, read from the radio (the application area from 0x08008000): CRC-32 (IEEE) of each window as placed
static const codec_desc_window_t v020223_tables[1] = { { 0x080C000Cu, 0x25C93u, 0xB7965456u } };
static const stm32_codec_profile_t v020223 = {
	.tag = 0x17020223u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO, .code = CODEC_CODE, .code_len = 0xF15Cu,
	.code_crc = 0x1EF55879u, .tables = v020223_tables, .windows = 1, .at = ENTRIES,
};

static const stm32_codec_profile_t *const profiles[] = { &v020223 };
const stm32_codec_profiles_t stm32_codec_profiles = { profiles, 1 };

#endif	// CONFIG_DMR
