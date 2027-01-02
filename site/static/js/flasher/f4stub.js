// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Cortex-M flash stubs over WebSerial (the STM32F4 stub, docs/spec/stub-stm32f4.md, the GD32F30x stub,
// stub-gd32f30x.md, and the AT32F43x stub, stub-at32f43x.md; one protocol engine, stub/common): updating a radio that already runs RadioFoundry without its
// bootloader, ported from stub/f4stub.py (its protocol, its write order, its checks). A running RadioFoundry built with
// CONFIG_STUB_ENTRY=y takes the stub over its debug link and jumps to it; the stub then reads and writes the internal
// flash from the application base up (and on the STM32F4 the SPI flash). The bootloader's sectors are never written, so
// the bootloader's own route always works afterwards, and a stock radio still needs it first.
//
// The target (TARGETS) is the chip's, never the radio's: a board names it (f4stub.boards.<id>.target), an image by its
// header's magic, a running stub by HELLO's name. One image per target serves every radio on it. The radio's facts
// (the bootloader's end; on the STM32F4 also the SPI flash wiring and the crystal) go to it as a board record (CONFIG)
// made by stub/f4stub.py config_record() and carried in data/flash-boards.json (f4stub.boards.<id>.record), so the page
// and the Python tool send the same bytes. The stub writes nothing until it has accepted a record (status 0x11), and
// the page checks the echo in the next HELLO first.
//
// An install erases the sector at the application base first: from then until its first word is written at the very
// end, the bootloader doesn't start the application, so an update cut short leaves a radio the bootloader route
// finishes (on some radios only with the update mode keys held: the radio's Installing section).

import { be32, concat, crc32, equal, fromHex, sleep, toHex, u32le } from "./bytes.js";
import { FrameError, OK, Stub, StubError, refusal, unpack } from "./stub.js";
import * as protect from "./protect.js";
import { nandSize } from "./nandparts.js";
import { SHORT_REPLY, isRadioUsb } from "./adapter.js";

export const BLOCK = 4096, FLASH_BASE = 0x08000000, APP_BASE = 0x0800C000, STUB_RUN = 0x20000000;
export const F4_MAGIC = 0x46345342;	// 'F4SB': ERASE, XERASE and RESET carry it (the STM32F4 stub)
export const GD32_MAGIC = 0x47445342, GD32_SECTOR = 0x1000, GD32_SECTORS = 768;	// 'GDSB'; the GD32F30x stub's 4 KB sectors, up to 3 MB
export const AT32_MAGIC = 0x41545342, AT32_SECTOR = 0x1000, AT32_SECTORS = 1008;	// 'ATSB'; the AT32F43x stub's 4 KB sectors, up to 4032 KB
export const MEM_INTERNAL = 0, MEM_SPI = 1;
export const OP = { HELLO: 0x01, PEEK: 0x02, SUMS: 0x07, READ: 0x09, RESET: 0x0D, ERASE: 0x10, PROGRAM: 0x11, XERASE: 0x12, XPROGRAM: 0x13, CONFIG: 0x14, SREAD: 0x15, DRAW: 0x17 };
export const BADARG = 0x0D, REFUSED = 0x0F, NOCONFIG = 0x11;
// DRAW's commands (boot/boot_gfx.h BOOT_GFX_CMD_*, BOOT_SCREEN_*): the BL2's screen, on a radio with one
export const GFX = { START: 0x01, SCREEN: 0x03, TEXT: 0x05, BAR: 0x06, LIGHT: 0x07 }, SCREEN_FACTORY = 4;
// A TEXT command: line 0 or 1, ASCII
export const gfxText = (line, text) => [GFX.TEXT, line, text.length, ...Array.from(text, (c) => c.charCodeAt(0) & 0x7f)];
export const HELLO_CONFIGURED = 0x80, HELLO_LEN = 26, REC_LEN = 24;	// HELLO v4 without the record echo; the board record
export const CONFIG_VERSION = 4;	// the first protocol with CONFIG (3 added the image header and the watchdog feed)
export const SREG_VERSION = 5, SREG_LEN = 256, SREG_COUNT = 3;	// the SPI flash's security registers 1-3 (stub-stm32f4.md 6.2)
const SUM_MAX = 800, READ_PACK = 8, ERASE_TIMEOUT = 6000, READ_RETRIES = 8;
// after a read that needed retries: blocks per SUMS request, and how often wrong blocks are read again
const CHECK_BLOCKS = 64, READ_CHECKS = 3;
// On the radio's own USB port (adapter.js SHORT_REPLY): bytes per PEEK and blocks per SUMS
const PIECE = SHORT_REPLY, SUM_PIECE = 96;
// SUMS time a 4 KB block, ms: the internal flash, an SPI flash (about 0.5 MB/s), a bit-banged SPI NAND (a layout 2
// record; READ measured about 36 ms a block, SUMS loads each page twice)
const SUM_MS = { internal: 10, spi: 20, nand: 100 };
const be16 = (n) => new Uint8Array([(n >> 8) & 0xFF, n & 0xFF]);
const u16be = (b, o) => (b[o] << 8) | b[o + 1];
const u32be = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const isBlank = (b) => b.every((x) => x === 0xFF);

// The 4 KB program requests that put data at addr: [address, bytes], all-0xFF pieces skipped (erased already)
function* blocksToProgram(addr, data) {
	for (let off = 0; off < data.length; off += BLOCK) {
		const piece = data.subarray(off, off + BLOCK);
		if (!isBlank(piece)) yield [addr + off, piece];
	}
}
const memByte = (mem) => (mem === MEM_INTERNAL ? new Uint8Array(0) : new Uint8Array([mem]));

const hex8 = (n) => "0x" + n.toString(16).toUpperCase().padStart(8, "0");

// The image of a target from data/f4-stub.json: its targets.<key> entry ({sha256, run, protocol, data}); the top level is
// the STM32F4 image, as before targets came
export const f4StubEntry = (json, target = "stm32f4") => json.targets?.[target] || (target === "stm32f4" ? json : null);
export function f4Image(json, target = "stm32f4") {
	const e = f4StubEntry(json, target);
	if (!e) throw new StubError(`this page has no ${TARGETS[target]?.label || target} loader`);
	return Uint8Array.from(atob(e.data), (c) => c.charCodeAt(0));
}

// The image header (stub/stm32f4/f4stub_header.h, stub/gd32f30x/gd32stub_header.h, stub/at32f43x/at32stub_header.h): 16 bytes at 0x10, little endian,
// the magic naming the target. A watchdog build of RadioFoundry enters only a stub whose header has its target's magic,
// a version of at least the target's hdrMinVersion and the feed flag. null: no header (STM32F4 before version 3)
export const HDR = { OFFSET: 0x10, MAGIC: 0x48533446, LAYOUT: 1, SIZE: 16, VERSION_FEEDS_IWDG: 3, FLAG_FEEDS_IWDG: 0x1, FLAG_FEEDS: 0x1 };
export function f4StubHeader(image) {
	if (image.length < HDR.OFFSET + HDR.SIZE) return null;
	const v = new DataView(image.buffer, image.byteOffset + HDR.OFFSET, HDR.SIZE);
	const magic = v.getUint32(0, true), layout = v.getUint16(4, true), size = v.getUint16(6, true);
	const t = Object.values(TARGETS).find((x) => x.hdrMagic === magic);
	if (!t || layout < HDR.LAYOUT || size < HDR.SIZE) return null;
	const version = v.getUint32(8, true), flags = v.getUint32(12, true);
	const feeds = version >= t.hdrMinVersion && (flags & HDR.FLAG_FEEDS) !== 0;
	return { target: t.key, layout, size, version, flags, feeds, feedsIwdg: feeds && t.key === "stm32f4" };
}

// [{index, addr, size}] of a single-bank STM32F4: 4 x 16 KB, 64 KB, then 128 KB each
export function f405Sectors(flashKb = 1024) {
	const out = [];
	for (let i = 0, addr = FLASH_BASE; addr < FLASH_BASE + flashKb * 1024 && i < 12; i++) {
		const size = i < 4 ? 0x4000 : i === 4 ? 0x10000 : 0x20000;
		out.push({ index: i, addr, size });
		addr += size;
	}
	return out;
}

// [{index, addr, size}] the GD32F30x stub's engine sees: 4 KB sectors over the flash it reports (a stub before the
// two-byte ERASE reports 1 MB at most)
export function gd32Sectors(flashKb = 1024) {
	const out = [];
	for (let i = 0; i < Math.min(flashKb * 1024 / GD32_SECTOR, GD32_SECTORS); i++) out.push({ index: i, addr: FLASH_BASE + i * GD32_SECTOR, size: GD32_SECTOR });
	return out;
}

// [{index, addr, size}] the AT32F43x stub's engine sees: 4 KB sectors over the flash it reports (a stub before the
// two-byte ERASE reports 1 MB at most; the stub erases the 2 KB or 4 KB physical sectors each holds)
export function at32Sectors(flashKb = 1024) {
	const out = [];
	for (let i = 0; i < Math.min(flashKb * 1024 / AT32_SECTOR, AT32_SECTORS); i++) out.push({ index: i, addr: FLASH_BASE + i * AT32_SECTOR, size: AT32_SECTOR });
	return out;
}

// The targets (stub/f4stub.py TARGETS): HELLO's name, the ERASE / RESET magic, the header's magic and the first header
// version that may feed the watchdog, the first protocol with CONFIG, the flash map, the watchdog the stub feeds, the
// program unit (PROGRAM's alignment and length in bytes, and what the install's commit writes); for an SPI NAND: the
// first protocol whose PEEK reads it, with the count of failed ECC pages at badPages, and where the chip's unique ID is
export const TARGETS = {
	stm32f4: { key: "stm32f4", label: "STM32F4", hello: "F4STUB", magic: F4_MAGIC, hdrMagic: 0x48533446, hdrMinVersion: 3, configVersion: CONFIG_VERSION, sectors: f405Sectors, watchdog: "IWDG", unit: 4 },
	gd32f30x: { key: "gd32f30x", label: "GD32F30x", hello: "GDSTUB", magic: GD32_MAGIC, hdrMagic: 0x48534447, hdrMinVersion: 1, configVersion: 1, sectors: gd32Sectors, watchdog: "FWDGT", unit: 4, nandPeek: 2, badPages: 0x20000020, uid: 0x1FFFF7E8 },
	at32f43x: { key: "at32f43x", label: "AT32F43x", hello: "ATSTUB", magic: AT32_MAGIC, hdrMagic: 0x48535441, hdrMinVersion: 1, configVersion: 1, sectors: at32Sectors, watchdog: "WDT", unit: 4, uid: 0x1FFFF7E8 },
};

// Whether the chip's flash size register (the loader's HELLO, the debug link's INFO_CHIP: the same register) reads less
// than the flash the firmware owns. Some radios' chips read 512 KB while the board's flash reaches 1 MB (the codec sits
// in the top sectors): the loader refuses everything past the register's size, so their install goes through the
// bootloader. owned: [[lo, hi)] (data/f4-stub.json). An unknown size (null, 0) is not short
// The codec descriptor at the end of the codec flash (platform/cortexm/codec_desc.h)
const DESC_LEN = 0x80, DESC_MAGIC = 0x43534544;

// The segments the loader writes for a build merged with the codec: the build, then the codec's sectors (codec: [lo,
// hi), the board's) whole, 0xFF but for the codec's segments (stockfw.place's, descriptor last), which must lie in them
export function withCodec(segs, codecSegs, codec) {
	const [lo, hi] = codec;
	const buf = new Uint8Array(hi - lo).fill(0xFF);
	for (const [a, d] of codecSegs) {
		if (a < lo || a + d.length > hi) throw new StubError(`codec data at ${hex8(a)} is outside the codec's sectors`);
		buf.set(d, a - lo);
	}
	return [...segs, [lo, buf]];
}

// Whether head, the 8 bytes at base, begins the BL2 fs ({size, head}): its signature and a reset vector inside it
// (f4stub.py starts_with_stage)
export function startsWithStage(head, base, fs) {
	if (head.length < 8 || !fromHex(fs.head).every((x, i) => head[i] === x)) return false;
	const reset = (u32le(head, 4) & ~1) >>> 0;
	return reset >= base && reset < base + fs.size;
}

export const registerShort = (flashKb, owned) => !!flashKb && owned.some(([, hi]) => hi > FLASH_BASE + flashKb * 1024);

export class F4Stub extends Stub {
	// reopen: async (n) => a new stream, for a stub that enumerated again (the old port is gone), or null. n counts the
	// tries, so that each can take another port when several radios are plugged in.
	// board: the radio's entry of data/flash-boards.json f4stub.boards ({name, target, app_base, stub_id, record, v2_wiring,
	// owned, codec}), what configure() sends; without one the stub stays unconfigured and only the internal flash can be
	// read. target: the stub's target when no board says (default the STM32F4's). nandParts: data/flash-boards.json
	// nand_parts, which size an SPI NAND by its ID (nandparts.js)
	constructor(stream, { log = () => {}, retries = 3, reopen = null, board = null, target = null, nandParts = null } = {}) {
		super(stream, { log, retries });
		this.reopen = reopen;
		this.board = board;
		this.nandParts = nandParts;
		this.anyTarget = !board && !target;	// nobody named the chip: the loader that answers does (hello)
		this.t = TARGETS[board?.target || target || "stm32f4"];
		if (!this.t) throw new StubError(`no loader for the ${board?.target || target} chips on this page`);
		this.appBase = board?.app_base ?? APP_BASE;
		this.configured = false;	// the stub confirmed this.board's record (or, protocol 2, has its wiring built in)
		this.screen = true;		// draw on the BL2's screen until the radio says it has none
		this.screenOn = false;
		this.planned = new Map();	// part key => plan: an install's first plans, kept across its runs (planPart)
		this.part = null;		// the part being written: the loader's base is its base (parts)
		this.done = 0;			// bytes programmed of the install's total (program, writeImage)
		this.total = 0;
		this.onProgress = null;		// writeImage's progress(done, total)
		this.bl2 = null;		// the radio's BL2 {size, head} (data/flash-boards.json bl2), once known (committed)
	}

	async enterFromRFoundry(image, progress = () => {}, opts = {}) {
		const h = f4StubHeader(image);
		if (h && h.target !== this.t.key) throw new StubError(`this is the ${TARGETS[h.target].label} loader; this radio takes the ${this.t.label} one: nothing was sent`);
		if (!h && this.t.key !== "stm32f4") throw new StubError(`this image has no ${this.t.label} loader header: nothing was sent`);
		this.log(h ? `${this.t.label} stub image v${h.version}${h.feeds ? ", feeds the watchdog" : ""}` : "STM32F4 stub image without a header (older than version 3)");
		return super.enterFromRFoundry(image, progress, opts);
	}

	sectors() {
		return this.t.sectors(this.info?.flashKb);
	}

	// Status 0x11 is the stub's own refusal of a write before a board record; the rest stay the generic error
	async request(op, payload, opts) {
		try {
			return await super.request(op, payload, opts);
		} catch (e) {
			if (e.status === NOCONFIG) {
				this.configured = false;
				throw Object.assign(new StubError("the loader has no board configuration (status 0x11): nothing was written"), { status: NOCONFIG });
			}
			throw e;
		}
	}

	async hello({ retries = 0 } = {}) {
		const r = await this.request(OP.HELLO, new Uint8Array(0), { retries, timeout: 500 });
		const name = String.fromCharCode(...r.subarray(0, 6));
		const other = Object.values(TARGETS).find((x) => x.hello === name);
		if (this.anyTarget && other) this.t = other;
		if (name !== this.t.hello || r.length < 17) {
			throw new StubError(other ? `the ${other.label} loader answers; this radio takes the ${this.t.label} one` : `unexpected hello: not the ${this.t.label} stub`);
		}
		const i = {
			version: r[6], maxPayload: u16be(r, 7), flashKb: u16be(r, 9), rdp: r[11], adopted: !!(r[12] & 1), appBase: u32be(r, 13),
			spiSize: r.length >= 24 ? u32be(r, 17) : 0, spiId: r.length >= 24 ? toHex(r.subarray(21, 24)) : "",
			boardId: 0, record: new Uint8Array(0),
		};
		if (i.version >= this.t.configVersion) {
			// with CONFIG (STM32F4 version 4, every GD32F30x and AT32F43x version): board id, record length and the record echo after the JEDEC ID; app base 0 before a record
			if (r.length < HELLO_LEN || r.length !== HELLO_LEN + r[25]) throw new StubError(`HELLO v${i.version} is ${r.length} bytes: malformed`);
			i.boardId = r[12] & HELLO_CONFIGURED ? r[24] : 0;
			i.record = r.slice(HELLO_LEN);
			// Layout 2: the external memory is an SPI NAND, served up to the record's size (the largest part fitted)
			if (i.spiSize && i.record[1] === 2) i.spiSize = nandSize(i.spiId, i.spiSize, this.nandParts);
		} else if (i.appBase !== APP_BASE) {
			throw new StubError(`the stub reports the application at ${hex8(i.appBase)}, this page knows ${hex8(APP_BASE)}`);
		}
		this.info = i;
		if (!this.board && i.appBase) this.appBase = i.appBase;	// where its record puts the application (committed)
		// a stub left configured by an earlier run keeps its record: the echo alone tells whether it is this radio's
		this.configured = i.version >= this.t.configVersion ? this.echoes() : this.configured;
		return i;
	}

	// The last HELLO echoes exactly this radio's record, with the application base the page writes from
	echoes() {
		const b = this.board, i = this.info;
		return !!(b && i && i.version >= this.t.configVersion && i.boardId === b.stub_id && i.appBase === this.appBase && equal(i.record, this.record()));
	}

	// The board record this install sends: the loader's base is the start of the part being written (parts)
	record() {
		const rec = fromHex(this.board.record);
		if (this.part) new DataView(rec.buffer, rec.byteOffset).setUint32(this.t.key === "stm32f4" ? 8 : 4, this.part.base, false);
		return rec;
	}

	// The images an install writes, in order, each with its own commit (f4stub.py parts). Behind RadioFoundry's BL2
	// there are two: the BL2, which the radio's own bootloader starts and only its update mode stands in for, then the
	// application, which the BL2 starts and stands in for with its loader while it is missing. The BL2 goes first, only
	// when the image's differs, so a stop between the two leaves the old application under the new BL2, the pairing the
	// stage ABI allows (a BL2 runs every older application). Otherwise one part, the whole image, with no drawing (its screen code is being rewritten): a
	// board without a BL2, a radio that holds none, or a loader before CONFIG. fs: data/flash-boards.json bl2
	async parts(owned, segs, fs) {
		const base = this.board?.app_base ?? APP_BASE;
		const whole = [{ name: "firmware", base, owned, segs, screen: false }];
		if (!fs?.head || !this.board || this.info.version < this.t.configVersion || !startsWithStage(await this.peek(base, 8), base, fs)) return whole;
		const app = base + fs.size;
		const seg = segs.find(([a, d]) => a <= base && base < a + d.length);
		const head = seg ? seg[1].subarray(base - seg[0], base - seg[0] + fs.size) : new Uint8Array(0);
		if (head.length !== fs.size || !this.sectors().some((x) => x.addr === app)) return whole;
		const out = (await this.diff(head, base)).length ? [{ name: "BL2", base, owned: [[base, app]], segs: [[base, head]], screen: false }] : [];
		return [...out, {
			name: "application", base: app, screen: true,
			owned: [[app, owned[0][1]], ...owned.slice(1)],
			segs: segs.filter(([a, d]) => a + d.length > app).map(([a, d]) => [Math.max(a, app), d.subarray(Math.max(0, app - a))]),
		}];
	}

	// Point the loader at a part: its base, the floor and commit of every write until the next part
	async setPart(part) {
		this.part = part;
		this.appBase = part.base;
		this.configured = this.echoes();
		await this.configure();
	}

	// Send the radio's board record (CONFIG) and check the echo in the next HELLO; the stub writes nothing before. A stub
	// already configured with exactly this record is left as it is. A stub before protocol 4 has no CONFIG: its wiring is the
	// DM-1701's and MD-380's, built in, so it serves only a radio with that wiring (v2_wiring).
	async configure() {
		const b = this.board;
		if (!b) throw new StubError("no board profile for this radio: the loader stays unconfigured and nothing is written");
		if (this.info.version < this.t.configVersion) {
			if (!b.v2_wiring) throw new StubError(`this loader (protocol ${this.info.version}) has its SPI flash wiring built in and can't serve the ${b.name}: switch the radio off and on, then start again`);
			this.configured = true;
			return;
		}
		if (this.configured) return;
		const rec = this.record();
		try {
			await this.request(OP.CONFIG, rec, { retries: 0 });
		} catch (e) {
			this.configured = false;
			if (e.status === BADARG) throw new StubError(`the loader refused the ${b.name}'s board record: nothing was written`);
			throw e;
		}
		await this.hello({ retries: this.retries });	// a request like any other here: a damaged reply is asked for again
		if (!this.configured) {
			throw new StubError(`the loader did not take the ${b.name}'s board record (HELLO echoes ${toHex(this.info.record) || "none"}, application base ${hex8(this.info.appBase)}): nothing was written`);
		}
		const i = this.info;
		this.log(`loader configured for the ${b.name}: ${i.spiSize ? `SPI flash ${i.spiSize / 1024} KB (JEDEC ${i.spiId})` : "no SPI flash answered"}`);
	}

	needConfigured() {
		if (!this.configured) throw refusal(`the loader is not configured for ${this.board ? `the ${this.board.name}` : "this radio"}: nothing was written`);
	}

	// After the jump the stub either adopted RadioFoundry's USB device (the same port answers at once) or enumerated again (the
	// port goes away and comes back with the same serial number)
	async afterJump() {
		const until = Date.now() + 2000;
		while (Date.now() < until) {
			try {
				await this.drain(50);
				await this.hello();
				return this.attached();
			} catch (e) {
				await sleep(100);
			}
		}
		if (!this.reopen) throw new StubError("the loader does not answer on this port");
		this.log("waiting for the loader's USB port to come back");
		try { await this.s.close?.(); } catch (e) { /* gone */ }
		const end = Date.now() + this.reconnectMs;
		for (let n = 0; ; n++) {
			let opened = null;
			try {
				this.s = opened = await this.reopen(n);
				await this.hello();
				this.checkServes();	// another radio's port: the next try takes the next one
				return this.attached();
			} catch (e) {
				try { await opened?.close?.(); } catch (err) { /* gone */ }
				if (Date.now() > end) throw new StubError(`the loader's USB port did not come back within ${Math.round(this.reconnectMs / 1000)} s: switch the radio off and on (RadioFoundry starts again) and check the cable`);
				await sleep(300);
			}
		}
	}

	attached() {
		const i = this.info;
		const spi = i.spiSize ? `SPI flash ${i.spiSize / 1024} KB (JEDEC ${i.spiId})` : i.version >= this.t.configVersion && !this.configured ? "not configured yet" : "no SPI flash";
		this.log(`${this.t.label} stub v${i.version}: ${i.flashKb} KB flash, ${spi}, USB ${i.adopted ? "adopted from RadioFoundry" : "enumerated again"}`);
		return i;
	}

	needSpi() {
		if (this.info?.version >= this.t.configVersion) this.needConfigured();
		if (!this.info?.spiSize) throw new StubError(`the loader found no SPI flash (stub version ${this.info?.version})`);
	}

	// [{crc, blank}] per 4 KB block from addr (internal flash, or the SPI flash from 0), computed by the radio
	async blockSums(addr, count, mem = MEM_INTERNAL, opts = {}) {
		const out = [];
		while (count > 0) {
			const k = Math.min(count, this.ownUsb() ? SUM_PIECE : SUM_MAX);
			const ms = mem === MEM_INTERNAL ? SUM_MS.internal : this.info?.record?.[1] === 2 ? SUM_MS.nand : SUM_MS.spi;
			const r = await this.request(OP.SUMS, concat(be32(addr), be16(k), memByte(mem)), { timeout: 1000 + k * ms, ...opts });
			if (r.length !== 5 * k) throw new StubError(`SUMS reply is ${r.length} bytes, wanted ${5 * k}`);
			for (let i = 0; i < k; i++) out.push({ crc: u32be(r, i * 5), blank: r[i * 5 + 4] === 1 });
			addr += k * BLOCK;
			count -= k;
		}
		return out;
	}

	// Block addresses where the flash differs from data (whole 4 KB blocks from start)
	async diff(data, start, mem = MEM_INTERNAL) {
		const bad = [];
		const n = data.length / BLOCK;
		for (let off = 0; off < n; off += 256) {	// 1 MB per request: a slow SPI flash stays inside its time-out
			(await this.blockSums(start + off * BLOCK, Math.min(256, n - off), mem)).forEach(({ crc }, i) => {
				const o = (off + i) * BLOCK;
				if (crc32(data.subarray(o, o + BLOCK)) !== crc) bad.push(start + o);
			});
		}
		return bad;
	}

	// One READ request of `count` blocks from addr, streamed: yields {block, wire} per block, each checked by CRC
	// (FrameError when a record is malformed or a block doesn't match). readBlocks and linkBlocks read through it
	// (f4stub.py blocks). lz4: compressed where the stub offers it (not for the link check over a cable, which counts full frames)
	// reply, gap: how long to wait for each block's reply and, once it has begun, for more of it (Stub.readFrame)
	async *streamBlocks(addr, count, mem = MEM_INTERNAL, { lz4 = false, reply = 2000, gap = 0 } = {}) {
		this.s.clear();
		const payload = concat(be32(addr), new Uint8Array([count, lz4 ? 1 : 0]), memByte(mem));
		await this.s.write(concat(new Uint8Array([0x02, OP.READ, 0, payload.length, payload.reduce((x, y) => (x + y) & 0xFF, 0), 0x03]), payload));
		for (let i = 0; i < count; i++) {
			const a = addr + i * BLOCK;
			const [status, r] = await this.readFrame(reply, { gap });
			if (status !== OK) throw Object.assign(new StubError(`READ at ${hex8(a)} refused: status 0x${status.toString(16)}`), { status });
			if (r.length < 7 || r.length !== 7 + u16be(r, 5)) throw new FrameError("READ record malformed");
			const block = unpack(u32be(r, 0), r[4], r.subarray(7));
			if (!block) throw new FrameError(`${hex8(a)}: block does not match the radio's CRC`);
			yield { block, wire: r.length + 6 };
		}
	}

	// checkLink's read: blocks of the bootloader (never erased, so full blocks on a rerun too), streamed (READ), each
	// checked by CRC. Resolves the bytes they took on the cable
	async linkBlocks(count) {
		const n = Math.min(count, (this.appBase - FLASH_BASE) / BLOCK);
		if (this.ownUsb()) {
			// USB checks its own packets: what counts there is that the radio's data comes through (readPieces), each
			// reply the first time it is asked for: checkLink counts the lost ones
			const out = new Uint8Array(n * BLOCK);
			let sums;
			try {
				await this.readPieces(out, FLASH_BASE, { retries: 0 });
				sums = await this.blockSums(FLASH_BASE, n, MEM_INTERNAL, { retries: 0 });
			} catch (e) {
				if (e.transport) throw new FrameError(e.message);	// checkLink's answer to a link that fails
				throw e;
			}
			if (sums.some(({ crc }, i) => crc32(out.subarray(i * BLOCK, (i + 1) * BLOCK)) !== crc)) throw new FrameError("a block does not match the radio's CRC");
			return out.length;
		}
		let moved = 0;
		for await (const { wire } of this.streamBlocks(FLASH_BASE, n)) moved += wire;
		return moved;
	}

	// After an install stopped mid-write: the loader still runs. Its port answers again, or comes back (afterJump)
	async reconnect() {
		await sleep(300);
		await this.afterJump();
		this.checkServes();
		// stopped during a draw: the loader holds the board's own record, not the part's (draw)
		if (this.part && !this.configured) await this.configure();
	}

	// The loader that answered (its last HELLO) is configured for this radio, or for none yet
	checkServes() {
		const i = this.info;
		if (this.board && i.version >= this.t.configVersion && i.boardId && i.boardId !== this.board.stub_id)
			throw refusal(`the loader left running on this port serves another radio, not the ${this.board.name}: wrong port? Nothing was sent`);
	}

	// The firmware is complete: the image's first word (the commit, programmed last) is in, and behind a BL2 (fs) the
	// application's first word too, which its own part commits (parts). An install cut short
	// leaves one of them erased: the bootloader doesn't start the image, or the BL2 runs its loader (f4stub.py committed)
	async committed(fs = this.bl2) {
		const base = this.board?.app_base ?? this.appBase;
		const head = await this.peek(base, 8);
		if (fs?.head && startsWithStage(head, base, fs)) return u32le(await this.peek(base + fs.size, 4), 0) !== 0xFFFFFFFF;
		return u32le(head, 0) !== 0xFFFFFFFF;
	}

	// restartFirmware (Stub's one way out of the loader) leaves only once the commit word reads in (committed). A radio
	// whose state can't be read is not restarted either: the read's error stands (fails closed)

	// A loader an earlier visit left running (RadioFoundry silent, the radio's install stopped part way): taken over when
	// it serves this radio. Whether its flash is complete is read from the radio (writeImage, committed), not assumed
	async takeLeftRunning() {
		await this.drain(200);
		await this.hello({ retries: 1 });
		this.checkServes();
		this.log("RadioFoundry doesn't answer, but the loader an earlier visit left running does: carrying on with it");
		return this.attached();
	}

	// A loader an earlier visit left running on this stream (RadioFoundry silent), taken over, or null when none answers.
	// One serving another radio is refused: the refusal goes up, nothing sent but HELLO
	static async leftRunning(stream, opts) {
		const stub = new F4Stub(stream, opts);
		try {
			await stub.takeLeftRunning();
		} catch (e) {
			if (e.refusal) throw e;
			return null;
		}
		return stub;
	}

	// The internal flash read as the debug link's READ_MEM reads it (link.readMem: any address and length), so that what
	// reads through a link reads through the loader as well (codecsave.js describedCodec, readCodec)
	async readMem(addr, n) {
		const lo = addr - (addr % BLOCK), hi = Math.ceil((addr + n) / BLOCK) * BLOCK;
		return (await this.readFlash(lo, hi - lo)).subarray(addr - lo, addr - lo + n);
	}

	// n bytes (whole 4 KB blocks) from addr, every block checked against the radio's CRC-32. A read record names no
	// address, so after a retry one left over from a cut-short request could pass for another block: the radio's sums of
	// what was asked for then check the copy, and a block that differs is read again. progress(done, n, checking)
	async readFlash(addr, n, { mem = MEM_INTERNAL, progress = () => {}, signal } = {}) {
		if (addr % BLOCK || n % BLOCK) throw new StubError("reads are whole 4 KB blocks");
		const out = new Uint8Array(n);
		let retried = await this.readBlocks(out, addr, { mem, progress, signal });
		for (let pass = 0; retried; pass++) {
			await this.drain(500);
			const bad = [];
			for (let off = 0; off < n; off += CHECK_BLOCKS * BLOCK) {
				if (signal?.aborted) throw new StubError("stopped");
				const count = Math.min(CHECK_BLOCKS, (n - off) / BLOCK);
				(await this.blockSums(addr + off, count, mem)).forEach(({ crc }, i) => {
					const o = off + i * BLOCK;
					if (crc32(out.subarray(o, o + BLOCK)) !== crc) bad.push(o);
				});
				progress(off + count * BLOCK, n, true);
			}
			if (!bad.length) break;
			if (pass >= READ_CHECKS) throw new StubError(`${hex8(addr + bad[0])}: the read does not match the radio's checksum after ${pass + 1} tries`);
			this.log(`${bad.length} block(s) saved wrong (first ${hex8(addr + bad[0])}), reading them again`);
			for (const o of bad) await this.readBlocks(out.subarray(o, o + BLOCK), addr + o, { mem, signal });
		}
		return out;
	}

	// PEEK reads the SPI NAND too, in any length
	get peeksNand() { return this.t.nandPeek != null && this.info?.version >= this.t.nandPeek; }

	// NAND page reads since the loader started whose bit errors the chip's ECC couldn't correct; null: it doesn't count them
	async badPages() { return this.peeksNand ? u32le(await this.peek(this.t.badPages, 4), 0) : null; }

	// Whether the radio's unique ID is uid (hex)
	async uniqueId(uid) { return !this.t.uid || toHex(await this.peek(this.t.uid, 12)).toUpperCase() === uid.toUpperCase(); }

	ownUsb() { return isRadioUsb(this.s.port?.getInfo?.()); }

	// out from addr in the internal flash, in short PEEKs, one at a time (PIECE). A reply of another length answers an
	// earlier request: dropped, with whatever else is still on its way, and asked again. True when any piece was asked
	// again: a late reply of the same length could then pass for the next piece
	async readPieces(out, addr, { progress = () => {}, signal, retries = this.retries } = {}) {
		const before = this.retried;
		let again = false;
		for (let o = 0, wrong = 0; o < out.length; o += PIECE) {
			if (signal?.aborted) throw new StubError("stopped");
			const n = Math.min(PIECE, out.length - o);
			const r = await this.peek(addr + o, n, { retries });
			if (r.length !== n) {
				if (wrong++ >= retries) throw new StubError(`PEEK reply is ${r.length} bytes, wanted ${n}`);
				again = true;
				await this.drain(500);
				o -= PIECE;
				continue;
			}
			wrong = 0;
			out.set(r, o);
			progress(o + n, out.length);
		}
		return again || this.retried !== before;
	}

	// READ requests into out; true when any of them had to be asked again. On the radio's own USB port one reply cut
	// short is enough: every later read of the internal flash in this session goes in pieces, from the one that failed.
	// Only failures with nothing read between them count against the retries. The log line says whether the missing bytes
	// came late and whether the serial port reported errors
	async readBlocks(out, addr, { mem, progress = () => {}, signal }) {
		const n = out.length;
		let a = addr, fails = 0, pack = READ_PACK, retried = false;
		while (a < addr + n) {
			if (signal?.aborted) throw new StubError("stopped");
			const errors = this.s.lineErrors || 0;
			try {
				if (this.pieces && mem === MEM_INTERNAL) {
					const from = a;
					// each piece is checked by its frame: the caller checks the CRCs only after one was asked again
					if (await this.readPieces(out.subarray(from - addr), from, { signal, progress: (d) => {
						a = from + d;
						fails = 0;
						progress(a - addr, n);
					} })) retried = true;
					continue;
				}
				const count = Math.min(pack, (addr + n - a) / BLOCK);
				for await (const { block } of this.streamBlocks(a, count, mem, { lz4: true })) {
					out.set(block, a - addr);
					a += BLOCK;
					fails = 0;
					progress(a - addr, n);
				}
				pack = Math.min(READ_PACK, pack * 2);
			} catch (e) {
				if (!(e instanceof FrameError) && !e.transport) throw e;
				retried = true;
				pack = Math.max(1, pack >> 1);
				const had = this.s.received || 0;
				await this.drain(500);
				const seen = `${(this.s.received || 0) - had} bytes came after, ${(this.s.lineErrors || 0) - errors} serial errors`;
				if (++fails > READ_RETRIES) throw new StubError(`${hex8(a)}: no clean read after ${fails} tries (${e.message}; ${seen})`);
				this.log(`${hex8(a)}: ${e.message}, reading again (${seen})`);
				if (this.ownUsb()) this.pieces = true;
			}
		}
		return retried;
	}

	// The board's protected regions (data/f4-stub.json boards[id].protect, board.toml [[flash.protect]]): every erase and
	// program below checks them before it sends anything, whoever calls it
	guard(mem, start, end, action = "write") {
		try {
			protect.check(this.board?.protect, mem, start, end, action);
		} catch (e) {
			throw refusal(e.message);
		}
	}

	async erase(sector) {
		this.needConfigured();
		const sec = this.sectors().find((s) => s.index === sector);
		if (sec) this.guard("progmem", sec.addr - FLASH_BASE, sec.addr + sec.size - FLASH_BASE, "erase");
		// One byte up to sector 255, two (big endian) past it: a stub that reports a map that large takes them
		const num = sector < 256 ? new Uint8Array([sector]) : new Uint8Array([sector >> 8, sector & 0xFF]);
		return this.request(OP.ERASE, concat(num, be32(this.t.magic)), { retries: 0, timeout: ERASE_TIMEOUT });
	}

	// data (whole program units) at addr in pieces of up to 4 KB, all-0xFF pieces skipped
	// (erased already)
	async program(addr, data) {
		this.needConfigured();
		const u = this.t.unit;
		if (addr % u || data.length % u) throw new StubError(`program ${hex8(addr)}+${data.length}: whole ${u}-byte units only`);
		this.guard("progmem", addr - FLASH_BASE, addr + data.length - FLASH_BASE);
		for (const [a, piece] of blocksToProgram(addr, data)) {
			await this.request(OP.PROGRAM, concat(be32(a), piece), { retries: 0, timeout: 2000 });
			await this.advance(piece.length);
		}
	}

	// n more bytes programmed: the caller's progress, and the bar on the BL2's screen where the part being written may
	// draw, each only when the whole percent moves
	async advance(n) {
		if (!this.total) return;
		const was = Math.floor((this.done * 100) / this.total);
		this.done = Math.min(this.total, this.done + n);
		if (Math.floor((this.done * 100) / this.total) === was) return;
		this.onProgress?.(this.done, this.total);
		if (this.part?.screen) await this.showProgress(this.done, this.total);
	}

	// System reset: the bootloader runs, then the application (unless none is committed)
	async resetChip() {
		this.resetSent = false;
		try {
			await this.request(OP.RESET, be32(this.t.magic), { retries: 0 });
			this.resetSent = true;
		} catch (e) {
			// on the radio's own USB the reset takes the port, and maybe the reply, with it: sent when no answer came at all.
			// Not when the write itself failed, nor when the loader answered that it refused
			this.resetSent = !!e.transport && !e.answered;
			throw e;
		}
	}

	// The flash the stub sees must hold what the firmware owns (owned: [[lo, hi)]), on the target's map; the loader
	// refuses everything past the chip's flash size register
	checkChip(owned = []) {
		// More than 1 MB on the STM32F4 is a part with another sector map
		if (!this.info.flashKb || (this.t.key === "stm32f4" && this.info.flashKb > 1024)) throw refusal(`the chip reports ${this.info.flashKb} KB of flash; the STM32F405 radios have 1024`);
		if (registerShort(this.info.flashKb, owned)) throw refusal(`the chip's flash size register reads ${this.info.flashKb} KB, less than the flash the firmware owns, so the loader cannot write it: install in update mode instead`);
		const secs = this.sectors();
		const top = secs.length ? secs[secs.length - 1].addr + secs[secs.length - 1].size : FLASH_BASE;
		const need = Math.max(FLASH_BASE + 1, ...owned.map(([, hi]) => hi));	// not the codec: the loader never writes it
		if (top < need) throw refusal(`the chip reports ${this.info.flashKb} KB of flash; this radio's firmware runs to ${hex8(need)}`);
	}

	// The sector at a part's base: erased first, its first word programmed last (the commit)
	commitSector(base) {
		const s = this.sectors().find((x) => x.addr === base);
		if (!s) throw new StubError(`${hex8(base)} is not a sector start of the ${this.t.label} loader's map`);
		return s.index;
	}

	// {sectors: [{index, addr, size, data, kept}], changed: [index]} for every sector holding firmware-owned flash.
	// Owned bytes come from the segments (0xFF where they have none); the rest of a sector is read back from the radio
	// and written again unchanged (kept; no radio shares a sector since the codec moved). owned: [[lo, hi)] (data/f4-stub.json).
	// codec: [lo, hi), the codec's own sectors (default the board's): never written, except from a segment that covers
	// them whole (withCodec), and a plain image that would erase a sector the radio's codec descriptor names is refused
	// here, before anything is erased (guardCodec)
	async plan(owned, segs, codec = this.board?.codec ?? null, base = this.appBase) {
		owned = [...owned];
		if (codec && segs.some(([a, d]) => a === codec[0] && d.length === codec[1] - codec[0])) owned.push(codec);
		for (const [addr, data] of segs) {
			if (!owned.some(([lo, hi]) => lo <= addr && addr + data.length <= hi))
				throw refusal(`image data at ${hex8(addr)} is outside the flash the firmware owns: a codec-merged image or the wrong radio?`);
		}
		if (!segs.length || segs[0][0] !== base || segs[0][1].length < 8) throw refusal(`the image must start at ${hex8(base)} with the vector table`);
		const sp = (segs[0][1][0] | (segs[0][1][1] << 8) | (segs[0][1][2] << 16) | (segs[0][1][3] << 24)) >>> 0;
		if (sp < 0x20000000 || sp >= this.board.ram_end) throw refusal(`the image's first word ${hex8(sp)} is not a RAM stack pointer: the bootloader would not start it`);
		const sectors = [], changed = [];
		for (const sec of this.sectors()) {
			const end = sec.addr + sec.size;
			const parts = owned.filter(([lo, hi]) => lo < end && hi > sec.addr).map(([lo, hi]) => [Math.max(lo, sec.addr), Math.min(hi, end)]);
			if (!parts.length) continue;
			const whole = parts.length === 1 && parts[0][0] === sec.addr && parts[0][1] === end;
			const buf = whole ? new Uint8Array(sec.size).fill(0xFF) : await this.readFlash(sec.addr, sec.size);
			const kept = whole ? null : buf.slice();
			for (const [lo, hi] of parts) buf.fill(0xFF, lo - sec.addr, hi - sec.addr);
			for (const [addr, data] of segs) {
				const lo = Math.max(addr, sec.addr), hi = Math.min(addr + data.length, end);
				if (lo < hi) buf.set(data.subarray(lo - addr, hi - addr), lo - sec.addr);
			}
			sectors.push({ ...sec, data: buf, kept, parts });
			if ((await this.diff(buf, sec.addr)).length) changed.push(sec.index);
		}
		if (codec && !owned.includes(codec)) await this.guardCodec(codec, sectors.filter((x) => changed.includes(x.index)));
		return { sectors, changed };
	}

	// Refuse a plain image that would erase a sector holding the radio's codec (f4stub.py guard_codec). The descriptor at
	// the end of the codec flash says where every codec window is (docs/spec/codec-placement.md); a codec placed by an
	// earlier release can lie in what is now the application's flash. Moving it takes the build merged with the codec
	// (withCodec), made from a copy read back from the radio first
	async guardCodec(codec, changed) {
		const blk = await this.readFlash(codec[1] - BLOCK, BLOCK);
		const at = BLOCK - DESC_LEN, w = (i) => u32le(blk, at + 4 * i);
		if (w(0) !== DESC_MAGIC || w(1) !== 1 || w(6) < 1 || w(6) > 5) return;
		const wins = [[w(3), w(4)], ...Array.from({ length: w(6) }, (_, i) => [w(7 + 3 * i), w(8 + 3 * i)])];
		const hit = changed.filter((sec) => wins.some(([a, n]) => a < sec.addr + sec.size && a + n > sec.addr)).map((sec) => sec.index);
		// codecGuard: nothing was erased, so the page restarts the radio out of the loader into its firmware as it was
		if (hit.length) throw refusal(`sector(s) ${hit.join(", ")} hold the radio's codec (its descriptor at ${hex8(codec[1] - DESC_LEN)} says so), which this build would erase: nothing was written. Install with the codec read back from the radio or taken from the stock file, which moves it`, { codecGuard: true });
	}

	// After a request without a clean reply: the stub answers again, its late bytes gone, before anything else is sent.
	// A bare HELLO, as hello() would take the record of the moment (the board's own, during a draw) for the part's
	async resync(what, e) {
		this.log(`${what}: ${e.message}`);
		await sleep(300);
		await this.request(OP.HELLO, new Uint8Array(0), { retries: 2, timeout: 500 });	// request() clears the input first
	}

	// Draw commands on the BL2's screen; false when nothing was drawn. The loader finds the screen at its base, so
	// while a part behind the BL2 is written the board's own record goes in for the draw and the part's back after.
	// A refusal (no BL2 there), an older stub or a command refused end the tries. A reply lost on the way skips only
	// this draw, if the stub still answers
	async draw(cmds) {
		if (!this.screen) return false;
		const moved = !!this.board && this.appBase !== (this.board.app_base ?? APP_BASE);
		try {
			if (moved) await this.request(OP.CONFIG, fromHex(this.board.record), { retries: 0 });
			await this.request(OP.DRAW, new Uint8Array(cmds), { retries: 0 });
			return true;
		} catch (e) {
			if (e.transport) {
				await this.resync("draw", e);
				return false;
			}
			if (e.status === undefined) throw e;
			this.screen = false;
			return false;
		} finally {
			// The part's record back before the next write. CONFIG sets the same record each time, so it is sent again
			// when its reply is lost; a stub that stays silent stops the install here
			if (moved) await this.request(OP.CONFIG, this.record(), { retries: 2 });
		}
	}

	// The factory screen, "Updating" and the bar at done of total
	async showProgress(done, total) {
		const start = this.screenOn ? [] : [GFX.START, GFX.SCREEN, SCREEN_FACTORY, ...gfxText(0, "Updating")];
		if (await this.draw([...start, GFX.BAR, Math.min(100, Math.floor((done * 100) / Math.max(total, 1)))])) this.screenOn = true;
	}

	// Install a build: its parts (parts) one after the other, every one planned first, so a refusal comes before
	// anything is erased. onKept(sector) runs before anything is erased, for each sector to be rewritten that holds
	// bytes that are not the firmware's (keep a copy). progress(done, total) goes by the bytes programmed, and so does
	// the bar on the BL2's screen. keptFrom: Map(sector index => the copy saved before an earlier install erased it),
	// for a radio whose install stopped part way: such a sector's read-back may be erased, so without its copy the
	// install is refused (keptNeeded) rather than writing 0xFF over the bytes that are not the firmware's. Returns
	// {written, same} in sectors.
	async writeImage(owned, segs, { onKept = async () => {}, progress = () => {}, keptFrom = null, bl2 = null } = {}) {
		if (bl2) this.bl2 = bl2;	// before the read: behind a whole BL2, an application cut short leaves the radio incomplete
		await this.readState();	// first, before any step that can fail: an earlier install that stopped
		this.checkChip(owned);
		this.needConfigured();
		const parts = await this.parts(owned, segs, bl2);
		const plans = [];
		for (const part of parts) plans.push(await this.planPart(part, onKept, keptFrom));
		this.done = this.total = 0;
		this.onProgress = progress;
		for (const p of plans) {
			for (const sec of p.sectors) if (p.changed.includes(sec.index)) for (const [, d] of blocksToProgram(0, sec.data)) this.total += d.length;
		}
		let written = 0, same = 0;
		for (const [n, part] of parts.entries()) {
			const was = this.touched;
			const r = await this.writePart(part, plans[n]);
			// a part committed says nothing of the parts after it: one an earlier install cut short stays so
			if (n < parts.length - 1) this.touched ||= was;
			written += r.written;
			same += r.same;
		}
		this.planned.clear();	// the next install plans afresh
		return { written, same };
	}

	// A part's plan, made once per install and kept across its runs (keepWriting): a later run would read sectors this
	// one left erased or half written, so it keeps the first plan's content (and its copies already made) and only
	// asks again which sectors differ
	async planPart(part, onKept, keptFrom) {
		const was = this.planned.get(part.base);
		const same = was && was.segs.length === part.segs.length && was.segs.every(([a, d], i) => a === part.segs[i][0] && equal(d, part.segs[i][1]));
		if (same) {
			const changed = [];
			for (const sec of was.plan.sectors) if ((await this.diff(sec.data, sec.addr)).length) changed.push(sec.index);
			return { ...was.plan, changed };
		}
		let p = await this.plan(part.owned, part.segs, this.board?.codec ?? null, part.base);
		if (this.touched) p = this.keptBack(p, keptFrom);
		for (const i of p.changed) {	// before the first erase
			const sec = p.sectors.find((x) => x.index === i);
			this.guard("progmem", sec.addr - FLASH_BASE, sec.addr + sec.size - FLASH_BASE, "erase");
		}
		for (const i of p.changed) {
			const sec = p.sectors.find((x) => x.index === i);
			if (sec.kept) await onKept(sec);
		}
		this.planned.set(part.base, { segs: part.segs, plan: p });
		return p;
	}

	// Write one part, in the order the stub's interlock enforces with its base at the part's: erase the commit sector
	// (the one at the base), so the part's starter doesn't take it until the end, and program it except its first
	// unit; erase and program every other changed sector; verify all by CRC; program the first unit (the commit);
	// verify it
	async writePart(part, p) {
		await this.setPart(part);
		const first = this.commitSector(part.base), base = part.base, u = this.t.unit;
		const by = new Map(p.sectors.map((s) => [s.index, s]));
		const s3 = by.get(first);
		if (!p.changed.length) {
			// every sector holds the part already: the same build again, or a rerun after a stop that came once the
			// commit word was in. The commit checked as at the end of an install
			if (s3 && (await this.diff(s3.data.subarray(0, BLOCK), base)).length) throw new StubError("the commit word did not verify");
			this.log(`the radio already holds this build's ${part.name}`);
			this.touched = false;
			return { written: 0, same: p.sectors.length };
		}
		const order = [first, ...p.changed.filter((i) => i !== first)];
		if (!this.linkChecked) {
			await this.checkLink();	// nothing erased yet: a damaging link stops here
			this.linkChecked = true;
		}
		if (part.screen) await this.showProgress(this.done, this.total);	// the factory screen from the start, the BL2 whole
		this.log(`writing the ${part.name}: ${order.length} sector(s)`);
		this.touched = this.runWrote = true;	// from here the part's starter doesn't take it until the commit word
		await this.erase(first);
		await this.program(base + u, s3.data.subarray(u));
		for (const i of order.slice(1)) {
			await this.erase(i);
			await this.program(by.get(i).addr, by.get(i).data);
		}
		const bad = [];
		for (const i of order) {
			const want = i === first ? concat(new Uint8Array(u).fill(0xFF), s3.data.subarray(u)) : by.get(i).data;
			if ((await this.diff(want, by.get(i).addr)).length) bad.push(i);
		}
		if (bad.length) throw new StubError(`verify before the commit: sector(s) ${bad.join(", ")} differ. Nothing is committed: the radio starts in its bootloader until an install finishes`);
		await this.program(base, s3.data.subarray(0, u));	// the first unit, which holds the first word
		if ((await this.diff(s3.data.subarray(0, BLOCK), base)).length) throw new StubError("the commit word did not verify");
		this.touched = false;	// the commit word written and verified: complete again
		return { written: order.length, same: p.sectors.length - order.length };
	}

	// On a radio whose install stopped part way, the sectors to rewrite that hold bytes that are not the firmware's
	// take those bytes from the copy saved before that install erased them (keptFrom), where the radio's read-back
	// differs from the copy only in erased (0xFF) bytes. With no such copy the install is refused before any erase,
	// naming the sector and its saved file, never written over with what an erased sector reads
	keptBack(p, keptFrom) {
		const sectors = p.sectors.map((sec) => {
			if (!sec.kept || !p.changed.includes(sec.index)) return sec;
			const copy = keptFrom?.get(sec.index);
			const outside = (i) => !sec.parts.some(([lo, hi]) => i >= lo - sec.addr && i < hi - sec.addr);
			const fits = copy && copy.length === sec.size && sec.kept.every((b, i) => !outside(i) || b === copy[i] || b === 0xFF);
			if (!fits)
				throw refusal(`sector ${sec.index} holds bytes that are not the firmware's, and the install that stopped may have erased them: load the copy of sector ${sec.index} (${hex8(sec.addr)}) saved when that install began, to put them back. Nothing was written`, { keptNeeded: { index: sec.index, addr: sec.addr } });
			const data = sec.data.slice();
			for (let i = 0; i < data.length; i++) if (outside(i)) data[i] = copy[i];
			return { ...sec, data, kept: copy.slice() };
		});
		return { ...p, sectors };
	}

	// The SPI flash's three security registers (768 bytes), each checked against the stub's CRC-32 and read again when it
	// doesn't match. null: a stub before protocol 5, or a flash it doesn't send their commands to (not Winbond: BADARG)
	async sregReadAll({ tries = 3 } = {}) {
		if (!(this.info?.version >= SREG_VERSION)) return null;
		const out = new Uint8Array(SREG_LEN * SREG_COUNT);
		for (let reg = 1; reg <= SREG_COUNT; reg++) {
			for (let i = 0; ; i++) {
				let r;
				try {
					r = await this.request(OP.SREAD, new Uint8Array([reg]), { timeout: 2000 });
				} catch (e) {
					if (e.status === BADARG) return null;
					throw e;
				}
				if (r.length !== 5 + SREG_LEN) throw new StubError(`SREAD ${reg} reply is ${r.length} bytes, wanted ${5 + SREG_LEN}`);
				const data = r.subarray(5);
				if (crc32(data) === u32be(r, 1)) {
					out.set(data, (reg - 1) * SREG_LEN);
					break;
				}
				if (i + 1 >= tries) throw new StubError(`security register ${reg}: no read matching the stub's CRC after ${tries} tries`);
				this.log(`security register ${reg}: CRC mismatch, reading again`);
			}
		}
		return out;
	}

	// Write data (whole 4 KB sectors) into the SPI flash from start: only the sectors whose CRC differs are erased and
	// programmed (blank pieces skipped), each read back by the stub, then all checked again. A restore: the board's
	// protected regions are carved out, so the radio keeps its own bytes there. Returns {written, same}; protected
	// sectors count as same.
	async spiWrite(data, start = 0, { progress = () => {}, signal } = {}) {
		this.needSpi();
		if (start % BLOCK || data.length % BLOCK || start + data.length > this.info.spiSize) throw new StubError("SPI flash writes are whole 4 KB sectors inside the chip");
		const free = (a) => !protect.overlapping(this.board?.protect, "data", a, a + BLOCK).length;
		const todo = (await this.diff(data, start, MEM_SPI)).filter(free);
		for (const [n, a] of todo.entries()) {
			if (signal?.aborted) throw new StubError("stopped");
			const sec = data.subarray(a - start, a - start + BLOCK);
			this.guard("data", a, a + BLOCK, "erase");
			await this.request(OP.XERASE, concat(be32(a), be32(this.t.magic)), { retries: 0, timeout: 2000 });
			for (let off = 0; off < BLOCK; off += 1024) {
				const piece = sec.subarray(off, off + 1024);
				if (!isBlank(piece)) await this.request(OP.XPROGRAM, concat(be32(a + off), piece), { retries: 0, timeout: 2000 });
			}
			progress(n + 1, todo.length);
		}
		const bad = todo.length ? (await this.diff(data, start, MEM_SPI)).filter(free) : [];
		if (bad.length) throw new StubError(`SPI flash verify: ${bad.length} sector(s) differ, first at 0x${bad[0].toString(16)}`);
		return { written: todo.length, same: data.length / BLOCK - todo.length };
	}
}
