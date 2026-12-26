// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The CJK glyph face over TFTP (tftp_cjkfont.h, docs/spec/tftp.md 5.3).
//
// A face is too big for the staging area (hundreds of kilobytes against 256 KB), and doesn't need it: a broken one
// only costs a few glyphs on the screen. So it is written in place, in an order that never shows a broken one: the
// sector holding the header is erased first (the radio then has no face, the built-in table draws alone), the glyphs
// are programmed as they arrive, each read back, and the header is programmed last into its still erased bytes.
// Nothing here goes through the sector journal: the area holds nothing but the face.
#include <string.h>
#include "net/tftp_cjkfont.h"
#include "net/tftp_codeplug.h"
#include "board.h"
#include "storage/storage.h"
#include "ui/cjk_font.h"

#define SECTOR		STORAGE_SECTOR

static struct {
	bool on;			// a face is being written
	uint8_t h[CJK_FONT_FLASH_HEADER];
	uint32_t count;			// glyphs
	uint32_t done;			// glyph bytes written
	uint32_t erased;		// physical address up to which the sectors being written are erased
} d;

// cjkfont.bin's own transfer: the header as it comes in, the size announced
static struct {
	bool open;
	uint8_t h[CJK_FONT_FLASH_HEADER];
	uint32_t tsize;
} f;

static const hal_flash_map_t *map(void)
{
	return (board.flash != NULL && board.flash->size != 0 && board.flash->map != NULL) ? board.flash->map : NULL;
}

static bool fl_read(uint32_t addr, void *buf, uint32_t len)
{
	storage_lock();
	bool ok = board.flash->read(addr, buf, len);
	storage_unlock();
	return ok;
}

static bool fl_erase(uint32_t addr)
{
	storage_lock();
	bool ok = board.flash->erase(addr);
	storage_unlock();
	return ok;
}

// Program and read back
static bool fl_program(uint32_t addr, const uint8_t *buf, uint32_t len)
{
	storage_lock();
	bool ok = board.flash->write(addr, buf, len);
	storage_unlock();
	uint8_t b[64];
	for (uint32_t off = 0; ok && off < len; off += sizeof(b)) {
		uint32_t n = len - off < sizeof(b) ? len - off : sizeof(b);
		ok = fl_read(addr + off, b, n) && memcmp(b, buf + off, n) == 0;
	}
	return ok;
}

// The header's fields, if the radio can store it in an area of area_size bytes. The same rules the reader applies
// (cjk_font.c), so a stored image is always one it will use
static bool header_ok(const uint8_t *h, uint32_t area_size, const char **msg)
{
	uint32_t magic = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
	uint16_t start = (uint16_t)((uint16_t)h[4] | (uint16_t)h[5] << 8);
	uint16_t count = (uint16_t)((uint16_t)h[6] | (uint16_t)h[7] << 8);
	uint16_t glyph_bytes = (uint16_t)((uint16_t)h[8] | (uint16_t)h[9] << 8);
	uint16_t version = (uint16_t)((uint16_t)h[10] | (uint16_t)h[11] << 8);

	if (magic != CJK_FONT_FLASH_MAGIC) {
		*msg = "not a CJK glyph face";
		return false;
	}
	if (version != (uint16_t)CJK_FONT_FLASH_VERSION) {
		*msg = "the face's version isn't taken";
		return false;
	}
	if (glyph_bytes != CJK_FONT_BYTES) {
		*msg = "the face's glyph size isn't 32 bytes";
		return false;
	}
	if (count == 0 || (uint32_t)start + count > 0x10000u) {
		*msg = "the face's code points aren't in the BMP";
		return false;
	}
	if (CJK_FONT_FLASH_HEADER + (uint32_t)count * CJK_FONT_BYTES > area_size) {
		*msg = "the face doesn't fit in this radio";
		return false;
	}
	return true;
}

static int begin(const uint8_t *h, const char **msg)
{
	const hal_flash_map_t *m = map();
	memset(&d, 0, sizeof(d));
	if (m == NULL || board.flash == NULL || m->cjk_font_size == 0) {
		*msg = "this radio has no CJK face area";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	if (!header_ok(h, m->cjk_font_size, msg)) {
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	memcpy(d.h, h, sizeof(d.h));
	d.count = (uint16_t)((uint16_t)h[6] | (uint16_t)h[7] << 8);
	if (!fl_erase(m->cjk_font_addr)) {
		*msg = "flash erase failed";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	cjk_font_flash_reset();		// no face from here until the header is back
	d.erased = m->cjk_font_addr + SECTOR;
	d.on = true;
	return TFTP_OK;
}

// Glyph bytes at physical address p, in order
static int put_at(uint32_t p, const uint8_t *buf, uint32_t len, const char **msg)
{
	const hal_flash_map_t *m = map();
	while (d.erased < p + len) {
		if (d.erased < (p & ~(SECTOR - 1u))) {
			d.erased = p & ~(SECTOR - 1u);
		}
		if (d.erased >= m->cjk_font_addr + m->cjk_font_size) {
			*msg = "the face is longer than its area";
			return TFTP_FAIL(TFTP_ERR_FULL);
		}
		if (!fl_erase(d.erased)) {
			*msg = "flash erase failed";
			return TFTP_FAIL(TFTP_ERR_OTHER);
		}
		d.erased += SECTOR;
	}
	if (!fl_program(p, buf, len)) {
		*msg = "flash write failed";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	d.done += len;
	return TFTP_OK;
}

// Glyph bytes s.. of the stream (the glyphs back to back)
static int put_stream(uint32_t s, const uint8_t *buf, uint32_t len, const char **msg)
{
	const hal_flash_map_t *m = map();
	uint32_t total = d.count * CJK_FONT_BYTES;
	if (s != d.done || s + len > total) {
		*msg = "longer than its header says";
		return TFTP_FAIL(TFTP_ERR_FULL);
	}
	return put_at(m->cjk_font_addr + CJK_FONT_FLASH_HEADER + s, buf, len, msg);
}

// Glyph bytes at file offset off (the image as cjkfont.bin holds it): those inside the glyphs are written, the rest
// ignored
static int image(uint32_t off, const uint8_t *buf, uint32_t len, const char **msg)
{
	const hal_flash_map_t *m = map();
	if (!d.on || m == NULL) {
		return TFTP_OK;
	}
	uint32_t img = CJK_FONT_FLASH_HEADER;	// file offset of the first glyph byte
	uint32_t total = d.count * CJK_FONT_BYTES;
	uint32_t lo = off > img ? off : img;
	uint32_t hi = off + len < img + total ? off + len : img + total;
	if (lo < hi) {
		return put_stream(lo - img, buf + (lo - off), hi - lo, msg);
	}
	return TFTP_OK;
}

static int finish(const char **msg)
{
	const hal_flash_map_t *m = map();
	if (!d.on) {
		return TFTP_OK;
	}
	d.on = false;
	if (d.done != d.count * CJK_FONT_BYTES) {
		*msg = "the face ends early";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	if (m == NULL || !fl_program(m->cjk_font_addr, d.h, sizeof(d.h))) {
		*msg = "flash write failed";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	cjk_font_flash_reset();		// the face is in: the next lookup reads it
	return TFTP_OK;
}

// ---- cjkfont.bin ----

static bool open_read(uint32_t *size)
{
	const hal_flash_map_t *m = map();
	if (m == NULL || m->cjk_font_size < CJK_FONT_FLASH_HEADER || board.flash == NULL) {
		return false;
	}
	uint8_t h[CJK_FONT_FLASH_HEADER];
	if (!fl_read(m->cjk_font_addr, h, sizeof(h))) {
		return false;
	}
	const char *msg;
	if (!header_ok(h, m->cjk_font_size, &msg)) {
		return false;
	}
	uint16_t count = (uint16_t)((uint16_t)h[6] | (uint16_t)h[7] << 8);
	*size = CJK_FONT_FLASH_HEADER + (uint32_t)count * CJK_FONT_BYTES;
	return true;
}

static bool read_file(uint32_t off, uint8_t *buf, uint16_t len)
{
	const hal_flash_map_t *m = map();
	if (m == NULL || board.flash == NULL) {
		return false;
	}
	return fl_read(m->cjk_font_addr + off, buf, len);
}

static int open_write(uint32_t tsize, const char **msg)
{
	if (!tftp_codeplug_write_allowed()) {
		*msg = "codeplug writes are off (Settings > Connections)";
		return TFTP_FAIL(TFTP_ERR_ACCESS);
	}
	if (!storage_ready() || map() == NULL) {
		*msg = "the radio's flash isn't writable (foreign settings region?)";
		return TFTP_FAIL(TFTP_ERR_ACCESS);
	}
	if (tsize != 0 && tsize < CJK_FONT_FLASH_HEADER) {
		*msg = "cjkfont.bin starts with a 32-byte header";
		return TFTP_FAIL(TFTP_ERR_FULL);
	}
	memset(&f, 0, sizeof(f));
	d.on = false;
	f.tsize = tsize;
	f.open = true;
	return TFTP_OK;
}

static int write_file(uint32_t off, const uint8_t *buf, uint16_t len, const char **msg)
{
	if (!f.open) {
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	if (off < CJK_FONT_FLASH_HEADER) {
		uint32_t n = CJK_FONT_FLASH_HEADER - off < (uint32_t)len ? CJK_FONT_FLASH_HEADER - off : len;
		memcpy(f.h + off, buf, n);
		off += n;
		buf += n;
		len = (uint16_t)(len - n);
		if (off == CJK_FONT_FLASH_HEADER) {
			const hal_flash_map_t *m = map();
			if (m == NULL || m->cjk_font_size == 0) {
				*msg = "this radio has no CJK face area";
				return TFTP_FAIL(TFTP_ERR_OTHER);
			}
			if (!header_ok(f.h, m->cjk_font_size, msg)) {
				return TFTP_FAIL(TFTP_ERR_OTHER);
			}
			uint16_t count = (uint16_t)((uint16_t)f.h[6] | (uint16_t)f.h[7] << 8);
			uint32_t expected = CJK_FONT_FLASH_HEADER + (uint32_t)count * CJK_FONT_BYTES;
			if (f.tsize != 0 && f.tsize != expected) {
				*msg = "the size isn't what the header's count gives";
				return TFTP_FAIL(TFTP_ERR_FULL);
			}
			int r = begin(f.h, msg);
			if (r != TFTP_OK) {
				return r;
			}
		}
	}
	return len == 0 ? TFTP_OK : image(off, buf, len, msg);
}

static int commit(uint32_t size, const char **msg)
{
	f.open = false;
	if (size < CJK_FONT_FLASH_HEADER || !d.on) {
		d.on = false;
		*msg = "cjkfont.bin is shorter than its header";
		return TFTP_FAIL(TFTP_ERR_OTHER);
	}
	return finish(msg);
}

static void abort_write(void)
{
	f.open = false;
	d.on = false;		// the header stays erased: no face
}

const tftp_file_t tftp_cjkfont_file = {
	.name = "cjkfont.bin",
	.open_read = open_read,
	.read = read_file,
	.open_write = open_write,
	.write = write_file,
	.commit = commit,
	.abort = abort_write,
};
