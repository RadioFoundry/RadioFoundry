// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Read-only decoder for the matched external glyph pack.
#include "cjk-row-dict.h"
#include <string.h>

#define CJK_EXT_LIMIT 0x16000u
#define CJK_EXT_PAGES 82u
#define CJK_EXT_INDEX (32u + 8u * CJK_EXT_PAGES)

static uint32_t ext_le(const uint8_t *p, unsigned n)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint32_t)p[i] << (8u * i);
    return v;
}

static uint8_t ext_crc_byte(uint8_t c, uint8_t b)
{
    c ^= b;
    for (unsigned i = 0; i < 8; i++)
        c = (uint8_t)((c << 1) ^ ((c & 0x80u) ? 7u : 0u));
    return c;
}

/* Reader checks every request against the reserved window and flash map. */
static bool ext_read(uint32_t off, void *buf, uint32_t len)
{
    const hal_flash_t *f = board.flash;
    if (f == NULL || f->map == NULL || f->read == NULL ||
        f->size != 0x1000000u || f->erase_size != 4096u ||
        f->map->cjk_size != CJK_EXT_LIMIT ||
        f->map->cjk_addr % f->erase_size != 0u ||
        f->map->cjk_addr > f->size - CJK_EXT_LIMIT ||
        hal_flash_map_data_end(f->map, f->erase_size) > f->map->cjk_addr ||
        off >= CJK_EXT_LIMIT || len > CJK_EXT_LIMIT - off)
        return false;
    return f->read(f->map->cjk_addr + off, buf, len);
}

bool cjk_font_extension(uint32_t cp, uint8_t out[CJK_FONT_BYTES])
{
    uint8_t rec[37]; /* maximum: 4-byte mask + 32 raw bytes + CRC8 */
    if (cp < 0x4e00u || cp > 0x9fffu ||
        !ext_read(0, rec, 32) || memcmp(rec, cjk_ext_header, 32) != 0)
        return false;
    uint32_t size = ext_le(rec + 8, 4), count = ext_le(rec + 12, 4);
    uint32_t data = ext_le(rec + 20, 4);
    if (size > CJK_EXT_LIMIT || count > 21000u ||
        data != CJK_EXT_INDEX + count * 3u || data >= size)
        return false;
    if (!ext_read(32u + ((cp >> 8) - 0x4eu) * 8u, rec, 8)) return false;
    uint32_t lo = ext_le(rec, 2), n = ext_le(rec + 2, 2), rel = ext_le(rec + 4, 4);
    if (lo > count || n > count - lo || n > 256u || rel > size - data) return false;
    uint32_t hi = lo + n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (!ext_read(CJK_EXT_INDEX + mid * 3u, rec, 3)) return false;
        if (rec[0] < (uint8_t)cp) lo = mid + 1u;
        else if (rec[0] > (uint8_t)cp) hi = mid;
        else {
            uint32_t off = ext_le(rec + 1, 2);
            if (off >= size - data - rel) return false;
            uint32_t pos = data + rel + off, len = size - pos;
            if (len > sizeof rec) len = sizeof rec;
            if (len < 5 || !ext_read(pos, rec, len)) return false;
            uint32_t mask = ext_le(rec, 4), k = 4;
            uint16_t row = 0;
            uint8_t crc = ext_crc_byte(ext_crc_byte(0, (uint8_t)cp), (uint8_t)(cp >> 8));
            for (unsigned i = 0; i < 16; i++, mask >>= 2) {
                switch (mask & 3u) {
                case 0: row = 0; break;
                case 1: break;
                case 2:
                    if (k >= len - 1u) return false;
                    row = cjk_ext_rows[rec[k++]]; break;
                case 3:
                    if (k + 1u >= len - 1u) return false;
                    row = (uint16_t)((uint16_t)rec[k] << 8 | rec[k + 1]); k += 2; break;
                }
                out[2*i] = (uint8_t)(row >> 8);
                out[2*i+1] = (uint8_t)row;
                crc = ext_crc_byte(ext_crc_byte(crc, out[2*i]), out[2*i+1]);
            }
            return k < len && rec[k] == crc;
        }
    }
    return false;
}
