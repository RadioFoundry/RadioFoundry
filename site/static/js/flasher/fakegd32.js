// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated GD32F30x flash stub on a radio with an SPI NAND (docs/spec/stub-gd32f30x.md), for the practice mode and
// the Node tests (site/tests/stage.test.mjs): the engine's rules (stub/common/stubeng.c) as f4stub.js meets them. 4 KB
// sectors; nothing erased or programmed before CONFIG; the interlock on the sector at the record's application base
// (erased first, its first word last); PEEK of the program flash, density word and unique ID; the NAND read (READ, SUMS with the
// memory byte, PEEK with it from version 2; LZ4 when asked, as the stub), never written: an XERASE or XPROGRAM is counted in nandWrites and refused.

import { concat, crc32, le32 as le32b, u32le } from "./bytes.js";
import { encodeBlock } from "./lz4.js";
import { frame, parseFrames } from "./link.js";
import { STUB_MAGIC } from "./stub.js";

const OK = 0x05, BADOP = 0x0B, BADARG = 0x0D, REFUSED = 0x0F, FLASHERR = 0x10, NOCONFIG = 0x11;
const OP = { HELLO: 0x01, PEEK: 0x02, SUMS: 0x07, READ: 0x09, RESET: 0x0D, ERASE: 0x10, PROGRAM: 0x11, XERASE: 0x12, XPROGRAM: 0x13, CONFIG: 0x14, DRAW: 0x17 };
const MAGIC = 0x47445342, SECTOR = 0x1000, FLASH_BASE = 0x08000000, BLOCK = 4096;
const DENSITY = 0x1FFFF7E0, UID = 0x1FFFF7E8, BAD_PAGES = 0x20000020;

const be = (n, k) => Array.from({ length: k }, (_, i) => Math.floor(n / 2 ** (8 * (k - 1 - i))) & 0xFF);
const le32 = (n) => [n & 0xFF, (n >>> 8) & 0xFF, (n >>> 16) & 0xFF, (n >>> 24) & 0xFF];

export class FakeGd32Stub {
	// flash: the program flash from 0x08000000 (Uint8Array, 1 MB or less). density: SRAM KB << 16 | flash KB. nand: {addr:
	// bytes} blocks of the NAND that aren't erased; nandSize the size HELLO reports (the record's), jedec its ID. uid: 12 bytes.
	// version: the stub's (1 has no PEEK of the NAND and doesn't count failed ECC pages). busyAt, eccAt: block addresses where the chip
	// stays busy, and where a page fails its ECC
	constructor({ flash, density = (96 << 16) | 1024, nand = {}, nandSize = 128 << 20, jedec = [0xC8, 0xF1, 0x00], uid = Uint8Array.from({ length: 12 }, (_, i) => i * 17 + 3), version = 2 } = {}) {
		this.version = version;
		this.busyAt = new Set();
		this.eccAt = new Set();
		this.badPages = 0;
		this.flash = flash;
		this.density = density;
		this.nand = nand;
		this.nandSize = nandSize;
		this.jedec = jedec;
		this.uid = uid;
		this.rec = null;
		this.packed = 0;	// READ blocks sent LZ4-compressed
		this.erased = [];
		this.nandWrites = 0;
		this.resets = 0;
		this.draws = [];	// the command bytes of every DRAW drawn
		this.buf = new Uint8Array(0);
		this.lost = false;
	}

	// the stream f4stub.js reads (as link.js SerialStream)
	clear() { this.buf = new Uint8Array(0); }
	take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; }
	async close() {}
	reply(st, body = []) {
		const sum = body.reduce((x, y) => (x + y) & 0xFF, 0);
		const out = new Uint8Array(this.buf.length + 6 + body.length);
		out.set(this.buf);
		out.set([0x02, st, body.length >> 8, body.length & 0xFF, sum, 0x03], this.buf.length);
		out.set(body, this.buf.length + 6);
		this.buf = out;
	}

	base() { return this.rec ? ((this.rec[4] << 24) | (this.rec[5] << 16) | (this.rec[6] << 8) | this.rec[7]) >>> 0 : 0; }
	word(a) { const o = a - FLASH_BASE; return (this.flash[o] | (this.flash[o + 1] << 8) | (this.flash[o + 2] << 16) | (this.flash[o + 3] << 24)) >>> 0; }
	sectors() { return this.flash.length / SECTOR; }
	spiSize() { return this.rec && this.rec[1] === 2 ? this.nandSize : 0; }

	// a 4 KB block of a memory: 0 the program flash, 1 the NAND
	block(mem, a) {
		if (mem === 1) {
			if (this.eccAt.has(a)) this.badPages++;
			const d = this.nand[a];
			const out = new Uint8Array(BLOCK).fill(0xFF);
			if (d) out.set(d.subarray(0, BLOCK));
			return out;
		}
		const o = a - FLASH_BASE;
		return this.flash.subarray(o, o + BLOCK);
	}

	async write(f) {
		const op = f[1], p = f.subarray(6, 6 + ((f[2] << 8) | f[3]));
		const u32 = (o) => ((p[o] << 24) | (p[o + 1] << 16) | (p[o + 2] << 8) | p[o + 3]) >>> 0;
		const base = this.base(), commit = (base - FLASH_BASE) / SECTOR;
		if (op === OP.XERASE || op === OP.XPROGRAM) {
			this.nandWrites++;
			return this.reply(REFUSED);
		}
		if ([OP.ERASE, OP.PROGRAM].includes(op) && !this.rec) return this.reply(NOCONFIG);
		if (op === OP.HELLO) {
			const rec = this.rec || new Uint8Array(0);
			const kb = this.flash.length / 1024;
			return this.reply(OK, [...new TextEncoder().encode("GDSTUB"), this.version, ...be(4104, 2), ...be(kb, 2), 0xAA,
				1 | (this.rec ? 0x80 : 0), ...be(base, 4), ...be(this.spiSize(), 4), ...(this.spiSize() ? this.jedec : [0, 0, 0]),
				this.rec ? rec[0] : 0, rec.length, ...rec]);
		}
		if (op === OP.CONFIG) {
			const ok = (p.length === 8 && p[1] === 1 || p.length === 16 && p[1] === 2) && p[0] && !p[2] && !p[3];
			this.rec = ok ? p.slice() : null;
			return this.reply(ok ? OK : BADARG);
		}
		if (op === OP.PEEK) {
			const a = u32(0), n = (p[4] << 8) | p[5];
			if (p.length === 7) {
				if (this.version < 2 || p[6] !== 1 || !n || a + n > this.spiSize()) return this.reply(BADARG);
				const out = [];
				for (let b = a - (a % BLOCK); b < a + n; b += BLOCK) {
					if (this.busyAt.has(b)) return this.reply(FLASHERR);
					out.push(...this.block(1, b).subarray(Math.max(0, a - b), a + n - b));
				}
				return this.reply(OK, out);
			}
			if (a === BAD_PAGES && n === 4) return this.reply(OK, le32(this.badPages));
			const mem = a >= FLASH_BASE && a < FLASH_BASE + this.flash.length ? [...this.flash.subarray(a - FLASH_BASE, a - FLASH_BASE + n)]
				: { [DENSITY]: le32(this.density), [UID]: [...this.uid] }[a];
			if (!mem || n > mem.length) return this.reply(BADARG);
			return this.reply(OK, mem.slice(0, n));
		}
		if (op === OP.SUMS) {
			const a = u32(0), k = (p[4] << 8) | p[5], mem = p.length > 6 ? p[6] : 0, out = [];
			for (let i = 0; i < k; i++) {
				if (mem === 1 && this.busyAt.has(a + i * BLOCK)) return this.reply(FLASHERR);
				const blk = this.block(mem, a + i * BLOCK);
				out.push(...be(crc32(blk), 4), blk.every((x) => x === 0xFF) ? 1 : 0);
			}
			return this.reply(OK, out);
		}
		if (op === OP.READ) {
			const a = u32(0), mem = p.length > 6 ? p[6] : 0;
			if (mem === 1 && !this.spiSize()) return this.reply(BADARG);
			for (let i = 0; i < p[4]; i++) {
				if (mem === 1 && this.busyAt.has(a + i * BLOCK)) return this.reply(FLASHERR);
				const blk = this.block(mem, a + i * BLOCK), blank = blk.every((x) => x === 0xFF);
				const z = blank || p[5] !== 1 ? null : encodeBlock(blk);	// LZ4 when asked and smaller, as the stub
				const [method, data] = blank ? [2, []] : z && z.length < BLOCK ? [1, z] : [0, blk];
				this.packed += method === 1;
				this.reply(OK, [...be(crc32(blk), 4), method, ...be(data.length, 2), ...data]);
			}
			return;
		}
		if (op === OP.ERASE) {
			const i = p.length === 6 ? (p[0] << 8) | p[1] : p[0], mag = p.length === 6 ? u32(2) : u32(1);
			if (mag !== MAGIC || i >= this.sectors() || i < commit || (i !== commit && this.word(base) !== 0xFFFFFFFF)) return this.reply(REFUSED);
			this.flash.fill(0xFF, i * SECTOR, (i + 1) * SECTOR);
			this.erased.push(i);
			return this.reply(OK);
		}
		if (op === OP.PROGRAM) {
			const a = u32(0), d = p.subarray(4), o = a - FLASH_BASE;
			if (a < base || (a + d.length > base + SECTOR && this.word(base) !== 0xFFFFFFFF)) return this.reply(REFUSED);
			if (!this.flash.subarray(o, o + d.length).every((x) => x === 0xFF)) return this.reply(REFUSED);
			this.flash.set(d, o);
			return this.reply(OK);
		}
		if (op === OP.RESET) {
			this.resets++;
			return this.reply(OK);
		}
		if (op === OP.DRAW) {
			// drawn by the BL2 at the base (boot/boot_gfx.h BOOT_GFX_OFFSET: its magic), refused without one
			const o = this.base() - FLASH_BASE + 0x40;
			if (!this.rec || String.fromCharCode(...this.flash.subarray(o, o + 4)) !== "BGF1") return this.reply(REFUSED);
			this.draws.push([...p]);
			return this.reply(OK);
		}
		return this.reply(BADOP);
	}
}

// A radio information record (stagestub's INFO_LEN bytes) naming `model`, as a NAND block
export function infoBlock(model) {
	const b = new Uint8Array(BLOCK).fill(0xFF);
	b.fill(0, 0, 0x50);
	b.set(new TextEncoder().encode(model), 0x10);
	return b;
}

// A GD32F30x radio's USB port as the page sees it, from the debug link to the flash stub: `stub` (a FakeGd32Stub) is
// what the port becomes once a stub is entered. running: RadioFoundry runs, which offers `ram` bytes in STUB INFO and
// restarts into the BL2's loader on REBOOT mode 2; else the BL2's loader runs (no application), which answers
// PING, VERSION with stub=1 and the STUB commands, offers `loaderRam` bytes and holds no stub. reboot: what REBOOT
// mode 2 gets ("ok", "no_loader": refused with reason 6, "unknown": a build that doesn't know the mode, "tx": refused,
// transmitting). It is a link.js stream: the page gets it again from `reopen` after a restart
export class FakeGd32Radio {
	constructor({ stub, board = "board", running = false, ram = 0x1000, loaderRam = 0x8000, reboot = "ok", load = 0x20000000 } = {}) {
		Object.assign(this, { stub, board, ram, loaderRam, reboot, load });
		this.mode = running ? "firmware" : "loader";
		this.own = new Uint8Array(0);
		this.token = u32le(stub.uid, 0);
		this.reboots = 0;		// REBOOT requests accepted
		this.versions = running ? 0 : 1;		// VERSION requests since the restart into the loader (the first after a restart is still the firmware's)
		this.closed = 0;
		this.loaded = null;
		this.events = [];
	}

	// the stub takes the port once the reply that entered it has been read
	get active() { return this.mode === "stub" && this.own.length === 0 ? this.stub : this; }
	get buf() { return this.active === this ? this.own : this.stub.buf; }
	clear() { if (this.active === this) this.own = new Uint8Array(0); else this.stub.clear(); }
	take(n) {
		if (this.active !== this) return this.stub.take(n);
		const o = this.own.slice(0, n);
		this.own = this.own.slice(n);
		return o;
	}
	async close() { this.closed++; }
	get entered() { return this.mode === "stub"; }

	async write(data) {
		if (this.active !== this) return this.stub.write(data);
		for (const f of parseFrames(data)) this.answer(f);	// a loader answers frames of the debug link only: others are nobody's
	}

	reply(f, status, body = new Uint8Array(0)) {
		this.own = concat(this.own, frame(f.cmd | 0x80, f.seq, concat(new Uint8Array([status]), body)));
	}

	answer(f) {
		const p = f.payload;
		if (f.cmd === 0x01) return this.reply(f, 0, p);
		if (f.cmd === 0x02) {
			const loader = this.mode === "loader" && this.versions++ > 0;	// the first answer after a restart is still the firmware's
			return this.reply(f, 0, new TextEncoder().encode(`proto=1\ngit=0000000\nboard=${this.board}\ncodec=none\n${loader ? "stub=1\n" : ""}`));
		}
		if (this.mode === "firmware" && f.cmd === 0x0B) return this.reply(f, 0, concat(new Uint8Array(6), le32b(this.token), new Uint8Array(18)));
		if (this.mode === "firmware" && f.cmd === 0x0D) {
			if (this.reboot === "unknown") return this.reply(f, 1);
			if (this.reboot === "no_loader") return this.reply(f, 7, new Uint8Array([6]));
			if (this.reboot === "tx") return this.reply(f, 7, new Uint8Array([3]));
			if (p.length !== 5 || p[0] !== 2 || u32le(p, 1) !== this.token) return this.reply(f, 7, new Uint8Array([1]));
			this.reboots++;
			this.mode = "loader";
			this.versions = 0;
			this.events.push("restart into the loader");
			return this.reply(f, 0, new Uint8Array([0]));
		}
		if (f.cmd !== 0x1A) return this.reply(f, 1);
		const size = this.mode === "loader" ? this.loaderRam : this.ram;
		const op = p[0];
		if (op === 0) return this.reply(f, 0, concat(le32b(STUB_MAGIC), le32b(this.load), le32b(size), new Uint8Array([59, 0, 0]), le32b(0)));
		if (op === 1) {
			this.total = u32le(p, 5);
			this.crc = u32le(p, 9);
			this.loaded = new Uint8Array(Math.min(this.total, size));
			return this.reply(f, 0, le32b(0));
		}
		if (op === 2) {
			this.loaded.set(p.subarray(5), u32le(p, 1));
			return this.reply(f, 0, le32b(u32le(p, 1) + p.length - 5));
		}
		if (op === 3) {
			if (u32le(p, 1) !== STUB_MAGIC || !this.loaded || this.total > size || crc32(this.loaded) !== this.crc) return this.reply(f, 4);
			this.reply(f, 0);
			this.image = this.loaded;
			this.mode = "stub";
			this.stub.rec = null;	// a fresh stub: no board record yet
			this.events.push("stub entered");
			return;
		}
		return this.reply(f, 2);
	}
}
