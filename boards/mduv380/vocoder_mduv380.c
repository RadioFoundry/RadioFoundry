// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-UV380 vocoder: the radio's own AMBE+2 codec run in place from flash (docs/spec/codec-placement.md, "STM32 radios";
// the codec: docs/spec/codec-mduv380.md). Any build listed below can be the donor (TYT and Retevis, 18.11 to 219.74);
// they hold the same codec at their own addresses. The merge on the user's machine (rfoundry, tools/codec_extract.py,
// the web flasher) writes the codec's tables at their address in that build (cut to the codec's own data), its code
// right after them, word aligned, or at the start of sector 10 when it doesn't fit there, and the descriptor at the end
// of sector 11 (platform/cortexm/codec_desc.h). The code reaches its tables
// through absolute addresses, which don't change; the merge rewrites one pointer into the code and the 12 calls from
// the code kept in the table window back into the code (the codec map). The calls and the checks are the shared ones
// (platform/cortexm/hrc/vocoder.c); this file says which builds and where. Without a valid descriptor and codec,
// present() is false and the radio is FM only.
#include "../uv380_family/uvf.h"
#include "config.h"

#if CONFIG_DMR	// the whole file: DMR only
#include "hrc/vocoder.h"

#define CODEC_FLASH_LO		0x080C0000u	// sectors 10 and 11: the flash boards/mduv380/memory.ld leaves to the codec

// The id tools/rfoundry and the release manifests use for the codec (stockfw.py MDUV380_CODEC): one for every build,
// since it is the same codec, named after the first build supported. The radio keeps its codec across updates going
// forward only: a release older than the one that added a build's profile doesn't know its tag and finds no codec
#define CODEC_ID		"mduv380-1926-s11"

// Entry offsets from the code start: the UV380 family's codec, the same in every build (codec-mduv380.md). Not used:
// encode ECC +0x4E8 and FEC decode (+0xB54, +0xB68 or +0xB78 by build). The air frame FEC is ours (core/dmr/ambe)
// and matches the radio's own
#define CODEC_ENTRIES { .encode = 0x130, .decode = 0x5D8, .enc_init = 0x284, .fec_init = 0x4CC, .dec_init = 0x6D0, \
		.enc_params = 0x848, .enc_set = 0x1C0, .dec_set = 0x688 }

// Each build as the merge places it (tools/rfoundry/rfoundry/stockfw.py, "placed"): the descriptor's tag (the build
// letter and version), the code and the tables with the CRC-32 (IEEE 802.3) of each after the rewrites. The descriptor
// must carry exactly these

// V19.26 CSV
static const codec_desc_window_t v1926_tables[] = { { 0x080D8C94u, 0x1266Au, 0xCE661968u } };
static const stm32_codec_profile_t v1926 = {
	.tag = 0x00561926u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EB300u, .code_len = 0xF4BAu, .code_crc = 0x10AC40E0u, .tables = v1926_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D19.26 REC
static const codec_desc_window_t d1926_tables[] = { { 0x080DBC1Cu, 0x12672u, 0x7E080ADEu } };
static const stm32_codec_profile_t d1926 = {
	.tag = 0x00441926u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EE290u, .code_len = 0xF4AAu, .code_crc = 0x3367A6D0u, .tables = d1926_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.26 CSV-GPS
static const codec_desc_window_t p1926_tables[] = { { 0x080DB054u, 0x1270Au, 0x06DB6E3Cu } };
static const stm32_codec_profile_t p1926 = {
	.tag = 0x00501926u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080ED760u, .code_len = 0xF4BAu, .code_crc = 0x0AEE6C4Au, .tables = p1926_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S19.26 GPS-REC
static const codec_desc_window_t s1926_tables[] = { { 0x080DE01Cu, 0x12712u, 0xDED111EFu } };
static const stm32_codec_profile_t s1926 = {
	.tag = 0x00531926u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080F0730u, .code_len = 0xF4B6u, .code_crc = 0x11E43041u, .tables = s1926_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V18.11 CSV
static const codec_desc_window_t v1811_tables[] = { { 0x080D5B34u, 0x121EEu, 0x28A30A27u } };
static const stm32_codec_profile_t v1811 = {
	.tag = 0x00561811u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E7D24u, .code_len = 0xF6DEu, .code_crc = 0x0B1FFBD7u, .tables = v1811_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D18.11 REC
static const codec_desc_window_t d1811_tables[] = { { 0x080D8998u, 0x121F6u, 0x6249AF48u } };
static const stm32_codec_profile_t d1811 = {
	.tag = 0x00441811u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EAB90u, .code_len = 0xF6D2u, .code_crc = 0x8DB9F023u, .tables = d1811_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P18.11 CSV-GPS
static const codec_desc_window_t p1811_tables[] = { { 0x080D7674u, 0x1228Eu, 0x1AC8D7F3u } };
static const stm32_codec_profile_t p1811 = {
	.tag = 0x00501811u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E9904u, .code_len = 0xF6E2u, .code_crc = 0x229BC3B4u, .tables = p1811_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S18.11 GPS-REC
static const codec_desc_window_t s1811_tables[] = { { 0x080DA4D8u, 0x12296u, 0x87CA8BC7u } };
static const stm32_codec_profile_t s1811 = {
	.tag = 0x00531811u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EC770u, .code_len = 0xF6C2u, .code_crc = 0x21EBA180u, .tables = s1811_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V18.03 CSV
static const codec_desc_window_t v1803_tables[] = { { 0x080D49F4u, 0x12132u, 0xB84C8BA8u } };
static const stm32_codec_profile_t v1803 = {
	.tag = 0x00561803u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E6B28u, .code_len = 0xF6DEu, .code_crc = 0xFB39A876u, .tables = v1803_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D18.03 REC
static const codec_desc_window_t d1803_tables[] = { { 0x080D7858u, 0x1213Au, 0x901D342Fu } };
static const stm32_codec_profile_t d1803 = {
	.tag = 0x00441803u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E9994u, .code_len = 0xF6BEu, .code_crc = 0xAB2D790Fu, .tables = d1803_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P18.03 CSV-GPS
static const codec_desc_window_t p1803_tables[] = { { 0x080D6534u, 0x121D2u, 0x15D2D1B0u } };
static const stm32_codec_profile_t p1803 = {
	.tag = 0x00501803u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E8708u, .code_len = 0xF70Au, .code_crc = 0xBF2AB13Eu, .tables = p1803_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S18.03 GPS-REC
static const codec_desc_window_t s1803_tables[] = { { 0x080D9398u, 0x121EAu, 0x7D1A9F28u } };
static const stm32_codec_profile_t s1803 = {
	.tag = 0x00531803u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EB584u, .code_len = 0xF6CEu, .code_crc = 0x46C1D218u, .tables = s1803_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V16.06 CSV
static const codec_desc_window_t v1606_tables[] = { { 0x080D2DF4u, 0x12132u, 0x04E0E0FAu } };
static const stm32_codec_profile_t v1606 = {
	.tag = 0x00561606u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E4F28u, .code_len = 0xF6D6u, .code_crc = 0x4AED2DB5u, .tables = v1606_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P16.06 CSV-GPS
static const codec_desc_window_t p1606_tables[] = { { 0x080D4834u, 0x121C2u, 0xFE45795Cu } };
static const stm32_codec_profile_t p1606 = {
	.tag = 0x00501606u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E69F8u, .code_len = 0xF6FEu, .code_crc = 0x8766F9C8u, .tables = p1606_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V19.05 CSV
static const codec_desc_window_t v1905_tables[] = { { 0x080D7134u, 0x12376u, 0xDE3DDFACu } };
static const stm32_codec_profile_t v1905 = {
	.tag = 0x00561905u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E94ACu, .code_len = 0xF6DAu, .code_crc = 0x08D9A05Bu, .tables = v1905_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V17.05 CSV
static const codec_desc_window_t v1705_tables[] = { { 0x080D3434u, 0x12132u, 0xC47ADB5Fu } };
static const stm32_codec_profile_t v1705 = {
	.tag = 0x00561705u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E5568u, .code_len = 0xF70Au, .code_crc = 0xABB90954u, .tables = v1705_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P17.05 CSV-GPS
static const codec_desc_window_t p1705_tables[] = { { 0x080D4E74u, 0x121C2u, 0xB1B33C7Au } };
static const stm32_codec_profile_t p1705 = {
	.tag = 0x00501705u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E7038u, .code_len = 0xF6F6u, .code_crc = 0x8E589838u, .tables = p1705_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P18.16 CSV-GPS
static const codec_desc_window_t p1816_tables[] = { { 0x080D87F4u, 0x1228Eu, 0xD772CFADu } };
static const stm32_codec_profile_t p1816 = {
	.tag = 0x00501816u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EAA84u, .code_len = 0xF6F6u, .code_crc = 0x9C51AF50u, .tables = p1816_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S18.16 GPS-REC
static const codec_desc_window_t s1816_tables[] = { { 0x080DB618u, 0x12296u, 0x3D1F111Cu } };
static const stm32_codec_profile_t s1816 = {
	.tag = 0x00531816u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080ED8B0u, .code_len = 0xF6D2u, .code_crc = 0x1986B8FFu, .tables = s1816_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V19.06 CSV
static const codec_desc_window_t v1906_tables[] = { { 0x080D70F4u, 0x12376u, 0x22393F1Bu } };
static const stm32_codec_profile_t v1906 = {
	.tag = 0x00561906u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E946Cu, .code_len = 0xF6D6u, .code_crc = 0x25117C5Eu, .tables = v1906_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.06 CSV-GPS
static const codec_desc_window_t p1906_tables[] = { { 0x080D94B4u, 0x12416u, 0x02CB0AB8u } };
static const stm32_codec_profile_t p1906 = {
	.tag = 0x00501906u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EB8CCu, .code_len = 0xF6DEu, .code_crc = 0xB18F0F57u, .tables = p1906_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D19.06 REC
static const codec_desc_window_t d1906_tables[] = { { 0x080D9FD8u, 0x1237Eu, 0xFC5D583Au } };
static const stm32_codec_profile_t d1906 = {
	.tag = 0x00441906u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EC358u, .code_len = 0xF6C6u, .code_crc = 0x3F9B0B64u, .tables = d1906_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D19.20 REC
static const codec_desc_window_t d1920_tables[] = { { 0x080DAA58u, 0x1267Eu, 0x12B774DDu } };
static const stm32_codec_profile_t d1920 = {
	.tag = 0x00441920u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080ED0D8u, .code_len = 0xF3B2u, .code_crc = 0x56483C4Au, .tables = d1920_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.20 CSV-GPS
static const codec_desc_window_t p1920_tables[] = { { 0x080D9EF4u, 0x12716u, 0xD6DDC850u } };
static const stm32_codec_profile_t p1920 = {
	.tag = 0x00501920u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EC60Cu, .code_len = 0xF3AAu, .code_crc = 0xDAC8C76Cu, .tables = p1920_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S19.06 GPS-REC
static const codec_desc_window_t s1906_tables[] = { { 0x080DC418u, 0x1241Eu, 0x4931F21Cu } };
static const stm32_codec_profile_t s1906 = {
	.tag = 0x00531906u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EE838u, .code_len = 0xF6E6u, .code_crc = 0x00C3E1EFu, .tables = s1906_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S19.32 GPS-REC
static const codec_desc_window_t s1932_tables[] = { { 0x080DEA5Cu, 0x1272Eu, 0x136F5643u } };
static const stm32_codec_profile_t s1932 = {
	.tag = 0x00531932u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF4C6u, .code_crc = 0xBC180B5Cu, .tables = s1932_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V19.33 CSV
static const codec_desc_window_t v1933_tables[] = { { 0x080D96D4u, 0x12686u, 0x18E24C05u } };
static const stm32_codec_profile_t v1933 = {
	.tag = 0x00561933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EBD5Cu, .code_len = 0xF4B6u, .code_crc = 0xB922F125u, .tables = v1933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.33 CSV-GPS
static const codec_desc_window_t p1933_tables[] = { { 0x080DBA54u, 0x12726u, 0x7B71694Cu } };
static const stm32_codec_profile_t p1933 = {
	.tag = 0x00501933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EE17Cu, .code_len = 0xF4A2u, .code_crc = 0xB2440AD5u, .tables = p1933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D19.62 REC
static const codec_desc_window_t d1962_tables[] = { { 0x080DCFF0u, 0x126E6u, 0x78609264u } };
static const stm32_codec_profile_t d1962 = {
	.tag = 0x00441962u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EF6D8u, .code_len = 0xF496u, .code_crc = 0xC84F626Au, .tables = d1962_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D19.62 REC
static const codec_desc_window_t w10_d1962_tables[] = { { 0x080DCF30u, 0x126E6u, 0xD9031698u } };
static const stm32_codec_profile_t w10_d1962 = {
	.tag = 0x40441962u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EF618u, .code_len = 0xF4AEu, .code_crc = 0x5AD3CDCAu, .tables = w10_d1962_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S19.62 GPS-REC
static const codec_desc_window_t w10_s1962_tables[] = { { 0x080DF530u, 0x12786u, 0x1E3CF44Fu } };
static const stm32_codec_profile_t w10_s1962 = {
	.tag = 0x40531962u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF4BAu, .code_crc = 0x2B841275u, .tables = w10_s1962_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.65 CSV-GPS
static const codec_desc_window_t p1965_tables[] = { { 0x080DC5ECu, 0x1278Eu, 0x1D056FB2u } };
static const stm32_codec_profile_t p1965 = {
	.tag = 0x00501965u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EED7Cu, .code_len = 0xF4C2u, .code_crc = 0x76D260CAu, .tables = p1965_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V19.74 CSV
static const codec_desc_window_t v1974_tables[] = { { 0x080DA36Cu, 0x1272Eu, 0x605799E9u } };
static const stm32_codec_profile_t v1974 = {
	.tag = 0x00561974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080ECA9Cu, .code_len = 0xF4A6u, .code_crc = 0x54149419u, .tables = v1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D19.74 REC
static const codec_desc_window_t d1974_tables[] = { { 0x080DD330u, 0x12746u, 0xAC72D37Eu } };
static const stm32_codec_profile_t d1974 = {
	.tag = 0x00441974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EFA78u, .code_len = 0xF4BAu, .code_crc = 0x1924F763u, .tables = d1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P19.74 CSV-GPS
static const codec_desc_window_t p1974_tables[] = { { 0x080DC8ECu, 0x127CEu, 0x6E6FD4E0u } };
static const stm32_codec_profile_t p1974 = {
	.tag = 0x00501974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EF0BCu, .code_len = 0xF49Au, .code_crc = 0x97C6E76Bu, .tables = p1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S19.74 GPS-REC
static const codec_desc_window_t s1974_tables[] = { { 0x080DF8B0u, 0x127D6u, 0x8414A4A9u } };
static const stm32_codec_profile_t s1974 = {
	.tag = 0x00531974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF48Eu, .code_crc = 0x808DD9EEu, .tables = s1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W V19.74 CSV
static const codec_desc_window_t w10_v1974_tables[] = { { 0x080DA2ACu, 0x1272Eu, 0xAC3B0A5Au } };
static const stm32_codec_profile_t w10_v1974 = {
	.tag = 0x40561974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EC9DCu, .code_len = 0xF492u, .code_crc = 0xE86E3C65u, .tables = w10_v1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D19.74 REC
static const codec_desc_window_t w10_d1974_tables[] = { { 0x080DD270u, 0x12746u, 0x3F3E347Bu } };
static const stm32_codec_profile_t w10_d1974 = {
	.tag = 0x40441974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EF9B8u, .code_len = 0xF4BAu, .code_crc = 0xAA99FD17u, .tables = w10_d1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W P19.74 CSV-GPS
static const codec_desc_window_t w10_p1974_tables[] = { { 0x080DC86Cu, 0x127CEu, 0x3CA2A02Du } };
static const stm32_codec_profile_t w10_p1974 = {
	.tag = 0x40501974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EF03Cu, .code_len = 0xF4AEu, .code_crc = 0x1B9C0A2Bu, .tables = w10_p1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S19.74 GPS-REC
static const codec_desc_window_t w10_s1974_tables[] = { { 0x080DF870u, 0x127D6u, 0xC39C3679u } };
static const stm32_codec_profile_t w10_s1974 = {
	.tag = 0x40531974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF4C2u, .code_crc = 0x92924D87u, .tables = w10_s1974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D119.23 REC AES 256
static const codec_desc_window_t d11923_tables[] = { { 0x080E46DCu, 0x1268Eu, 0xD3ABE88Au } };
static const stm32_codec_profile_t d11923 = {
	.tag = 0x20441923u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF392u, .code_crc = 0x3B57D071u, .tables = d11923_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S119.24 GPS-REC AES 256
static const codec_desc_window_t s11924_tables[] = { { 0x080E6B1Cu, 0x1272Eu, 0xB45A709Eu } };
static const stm32_codec_profile_t s11924 = {
	.tag = 0x20531924u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF39Au, .code_crc = 0x954DA55Au, .tables = s11924_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D119.24 REC AES 256
static const codec_desc_window_t d11924_tables[] = { { 0x080E475Cu, 0x1268Eu, 0x7FC41A4Cu } };
static const stm32_codec_profile_t d11924 = {
	.tag = 0x20441924u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF386u, .code_crc = 0x034A7A31u, .tables = d11924_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V119.33 CSV AES 256
static const codec_desc_window_t v11933_tables[] = { { 0x080E2814u, 0x126B2u, 0xD846D18Du } };
static const stm32_codec_profile_t v11933 = {
	.tag = 0x20561933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3BEu, .code_crc = 0xDF78448Fu, .tables = v11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P119.33 CSV-GPS AES 256
static const codec_desc_window_t p11933_tables[] = { { 0x080E4B54u, 0x12752u, 0xE5C16189u } };
static const stm32_codec_profile_t p11933 = {
	.tag = 0x20501933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3AEu, .code_crc = 0x462C7F83u, .tables = p11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S119.33 GPS-REC AES 256
static const codec_desc_window_t s11933_tables[] = { { 0x080E7A1Cu, 0x1275Au, 0xE2B9BBF2u } };
static const stm32_codec_profile_t s11933 = {
	.tag = 0x20531933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3AAu, .code_crc = 0x5FB1BC8Fu, .tables = s11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S119.38 GPS-REC AES 256
static const codec_desc_window_t s11938_tables[] = { { 0x080E7C1Cu, 0x1277Au, 0x3C175ED8u } };
static const stm32_codec_profile_t s11938 = {
	.tag = 0x20531938u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF38Eu, .code_crc = 0xB5973E07u, .tables = s11938_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W V119.33 CSV AES 256
static const codec_desc_window_t w10_v11933_tables[] = { { 0x080E2754u, 0x126B2u, 0xCC1DC576u } };
static const stm32_codec_profile_t w10_v11933 = {
	.tag = 0x60561933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3AEu, .code_crc = 0xDAC92918u, .tables = w10_v11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D119.33 REC AES 256
static const codec_desc_window_t w10_d11933_tables[] = { { 0x080E55DCu, 0x126BAu, 0xC0F61B3Cu } };
static const stm32_codec_profile_t w10_d11933 = {
	.tag = 0x60441933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3BEu, .code_crc = 0x71F8FE0Bu, .tables = w10_d11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S119.33 GPS-REC AES 256
static const codec_desc_window_t w10_s11933_tables[] = { { 0x080E795Cu, 0x1275Au, 0x5EA3CD20u } };
static const stm32_codec_profile_t w10_s11933 = {
	.tag = 0x60531933u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF396u, .code_crc = 0xBAB02C5Au, .tables = w10_s11933_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D219.43 REC AES 255
static const codec_desc_window_t d21943_tables[] = { { 0x080E5DA8u, 0x126DAu, 0x469E51FBu } };
static const stm32_codec_profile_t d21943 = {
	.tag = 0x80441943u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF39Eu, .code_crc = 0xCACA989Fu, .tables = d21943_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S219.43 GPS-REC AES 255
static const codec_desc_window_t s21943_tables[] = { { 0x080E8368u, 0x1277Au, 0xC1D4E126u } };
static const stm32_codec_profile_t s21943 = {
	.tag = 0x80531943u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3BAu, .code_crc = 0xE2268112u, .tables = s21943_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D219.43 REC AES 255
static const codec_desc_window_t w10_d21943_tables[] = { { 0x080E5CE8u, 0x126DAu, 0xE58708BBu } };
static const stm32_codec_profile_t w10_d21943 = {
	.tag = 0xC0441943u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF38Eu, .code_crc = 0xDBEFEBD5u, .tables = w10_d21943_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V219.60 CSV AES 255
static const codec_desc_window_t v21960_tables[] = { { 0x080E322Cu, 0x1272Au, 0xE880FF1Bu } };
static const stm32_codec_profile_t v21960 = {
	.tag = 0x80561960u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3BEu, .code_crc = 0x620F4AC5u, .tables = v21960_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P219.60 CSV-GPS AES 255
static const codec_desc_window_t p21960_tables[] = { { 0x080E57ACu, 0x127CAu, 0xC76CFEB9u } };
static const stm32_codec_profile_t p21960 = {
	.tag = 0x80501960u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF39Au, .code_crc = 0x307BE6B5u, .tables = p21960_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S219.43 GPS-REC AES 255
static const codec_desc_window_t w10_s21943_tables[] = { { 0x080E82A8u, 0x1277Au, 0xE49417ACu } };
static const stm32_codec_profile_t w10_s21943 = {
	.tag = 0xC0531943u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3A6u, .code_crc = 0x92171707u, .tables = w10_s21943_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S219.54 GPS-REC AES 255
static const codec_desc_window_t w10_s21954_tables[] = { { 0x080D8F90u, 0x10D64u, 0x13ACA77Du } };
static const stm32_codec_profile_t w10_s21954 = {
	.tag = 0xC0531954u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080E9CF4u, .code_len = 0xF3B2u, .code_crc = 0x72B0EBB9u, .tables = w10_s21954_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S219.62 GPS-REC AES 255
static const codec_desc_window_t s21962_tables[] = { { 0x080E8A74u, 0x127E2u, 0x890727F1u } };
static const stm32_codec_profile_t s21962 = {
	.tag = 0x80531962u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF38Eu, .code_crc = 0x5914E57Bu, .tables = s21962_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W V219.65 CSV AES 255
static const codec_desc_window_t w10_v21965_tables[] = { { 0x080E35ECu, 0x1274Au, 0x131A815Fu } };
static const stm32_codec_profile_t w10_v21965 = {
	.tag = 0xC0561965u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3C2u, .code_crc = 0x73633D0Au, .tables = w10_v21965_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D219.62 REC AES 255
static const codec_desc_window_t w10_d21962_tables[] = { { 0x080E63B4u, 0x12742u, 0x4B0D69B2u } };
static const stm32_codec_profile_t w10_d21962 = {
	.tag = 0xC0441962u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF386u, .code_crc = 0xA029C5F5u, .tables = w10_d21962_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D219.71 REC AES 255
static const codec_desc_window_t w10_d21971_tables[] = { { 0x080D9BDCu, 0x10DC4u, 0x4E11B6BDu } };
static const stm32_codec_profile_t w10_d21971 = {
	.tag = 0xC0441971u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080EA9A0u, .code_len = 0xF3BAu, .code_crc = 0xBA95EC5Fu, .tables = w10_d21971_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// V219.74 CSV AES 255
static const codec_desc_window_t v21974_tables[] = { { 0x080E396Cu, 0x1278Au, 0xEF3C7105u } };
static const stm32_codec_profile_t v21974 = {
	.tag = 0x80561974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3B2u, .code_crc = 0x254A2827u, .tables = v21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// D219.74 REC AES 255
static const codec_desc_window_t d21974_tables[] = { { 0x080E6774u, 0x127A2u, 0xE588E20Fu } };
static const stm32_codec_profile_t d21974 = {
	.tag = 0x80441974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3A6u, .code_crc = 0x3E5C5BC2u, .tables = d21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// P219.74 CSV-GPS AES 255
static const codec_desc_window_t p21974_tables[] = { { 0x080E5EECu, 0x1282Au, 0x9418379Du } };
static const stm32_codec_profile_t p21974 = {
	.tag = 0x80501974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3B2u, .code_crc = 0xBA895AC5u, .tables = p21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// S219.74 GPS-REC AES 255
static const codec_desc_window_t s21974_tables[] = { { 0x080E8D34u, 0x12832u, 0x0B8910A3u } };
static const stm32_codec_profile_t s21974 = {
	.tag = 0x80531974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF392u, .code_crc = 0x87BCEDF2u, .tables = s21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W V219.74 CSV AES 255
static const codec_desc_window_t w10_v21974_tables[] = { { 0x080E38ACu, 0x1278Au, 0x5C092FDDu } };
static const stm32_codec_profile_t w10_v21974 = {
	.tag = 0xC0561974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3A6u, .code_crc = 0x6A67A328u, .tables = w10_v21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W D219.74 REC AES 255
static const codec_desc_window_t w10_d21974_tables[] = { { 0x080E66B4u, 0x127A2u, 0x60ACDF51u } };
static const stm32_codec_profile_t w10_d21974 = {
	.tag = 0xC0441974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3AAu, .code_crc = 0xD68C85D5u, .tables = w10_d21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W P219.74 CSV-GPS AES 255
static const codec_desc_window_t w10_p21974_tables[] = { { 0x080E5E6Cu, 0x1282Au, 0xE429F823u } };
static const stm32_codec_profile_t w10_p21974 = {
	.tag = 0xC0501974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF3BAu, .code_crc = 0x84C3921Cu, .tables = w10_p21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 10 W S219.74 GPS-REC AES 255
static const codec_desc_window_t w10_s21974_tables[] = { { 0x080E8CB4u, 0x12832u, 0x64B8EF5Cu } };
static const stm32_codec_profile_t w10_s21974 = {
	.tag = 0xC0531974u, .id = CODEC_ID, .flash_lo = CODEC_FLASH_LO,
	.code = 0x080C0000u, .code_len = 0xF38Eu, .code_crc = 0x4703BB9Fu, .tables = w10_s21974_tables, .windows = 1,
	.at = CODEC_ENTRIES,
};

// 19.26 first: the builds most radios carry
static const stm32_codec_profile_t *const profiles[] = {
	&v1926, &d1926, &p1926, &s1926, &v1811, &d1811, &p1811, &s1811, &v1803, &d1803, &p1803, &s1803, &v1606, &p1606,
	&v1905, &p1816, &s1816, &v1906, &p1906, &d1906, &d1920, &p1920, &p1933, &d1962, &v1974, &d1974, &p1974, &s1974,
	&w10_v1974, &w10_d1974, &w10_p1974, &w10_s1974, &d11923, &s11924, &v11933, &w10_d21943, &v21960, &p21960,
	&w10_s21943, &s21962, &w10_v21965, &w10_d21971, &v21974, &d21974, &p21974, &s21974, &w10_v21974, &w10_d21974,
	&w10_p21974, &w10_s21974, &v1705, &p1705, &s1906, &s1932, &v1933, &w10_d1962, &w10_s1962, &p1965, &d11924,
	&p11933, &s11933, &s11938, &w10_v11933, &w10_d11933, &w10_s11933, &d21943, &s21943, &w10_s21954, &w10_d21962
};
const stm32_codec_profiles_t stm32_codec_profiles = { profiles, (uint8_t)(sizeof profiles / sizeof profiles[0]) };

#endif	// CONFIG_DMR
