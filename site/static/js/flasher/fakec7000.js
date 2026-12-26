// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated HR_C7000 radio on its programming cable, for the tests and the flasher's simulated mode
// (#sim=<board>-stock): the serial boot ROM's short window after power-on or a soft reset, the firmware it then starts
// (stock, or RadioFoundry answering the debug link VERSION and STUB commands), and the stub's protocol over a model of the two
// flash chips (erase sets a sector to 0xFF, programming only clears bits). The ROM side and the stub side follow
// stub/stubtool.py's FakeRadio. Bytes reach the host no faster than a 115200 baud cable would carry them (times
// `speed`).
//
// rx2: the radio has a second SoC behind RadioFoundry (a board's flash.second): DL_CMD_RX2 answers, and its BRIDGE
// hands the cable to the second SoC's BL2, which this model plays with the same stub. rx2: {progmem} gives the
// second SoC its own program flash, in place while the bridge is up; the first SoC's RadioFoundry answers again after the stub's
// reset (standing in for the first SoC's restart after a quiet spell). The exit sequence (BRIDGE_EXIT alone, with 2 ms
// of quiet before and after: docs/spec/rx2-link.md 4.1) ends the bridge at once: the first SoC restarts, and the event
// "bridge exit" records it. rx2: {stock} is a second SoC without RadioFoundry: it does not answer the first, and the
// bridge reaches nothing.
//
// The universal stub's PASS (op 0x0F, protocol 8; stubPass false: protocol 7) hands the cable to the second SoC: with
// the UART's pins routed (IO_DIPLEX0 bits 13 and 14, poked first), the rx2 STUB frame that follows makes the second SoC's
// RadioFoundry start its BL2, which offers the boot ROM handshake. Its stub's reset restarts the second SoC
// only. The exit sequence alone gives the cable back to the first SoC's stub, which answers 05 with the byte 1.
//
// A stock firmware with a USMART console (usmart: its build) also answers the debug console the page loads the stub
// through (usmart.js): framed read_addr / write_addr over a model of its RAM, and the hijack word that starts what was
// written. Its version string is in RAM as the firmware fills it in at boot (variant: the hardware code after "909E."),
// while the program flash holds the placeholder. The same firmware answers the vendor programming software's identify
// ("Flash Read ...", iap.js probe) with that string, and then stops answering its console until the next power-on;
// faults.consoleSilent: a console that never answers (the identify still does). faults.consoleSpaceOnly: one that
// takes only "@AT ".
//
// faults.nandEcc: byte addresses on the NAND whose 2 KB page has more bit errors than its ECC corrects: the stub's
// sector reads and sums of it answer status 0x0D, and a page read of it (0x13) leaves the status feature's ECC bits 2
// with the page in the cache as the chip holds it.
//
// A radio with the Baofeng updater (loaderId: the ID its loader answers) enters it when switched on with its keys
// held (powerOn({ keys: true })): FakeBfLoader, the radio side of bfloader.js, erases the application area and writes
// the blocks it takes into the program flash.
//
// A radio with the serial IAP update mode (iap: {} from fakeC7000Options; a board's update_mode "iap") enters it when
// switched on with its keys held, or by itself when its application area is empty: the main SoC's loader (IAP_A on the
// screen). holdSk1() switches a radio with two SoCs to the other SoC's loader and back. Each loader answers the read-only
// request ("Flash Read ", one page per "Read", then ChecksumR and IAPReady) from its own SoC's NAND, whose calibration
// pages differ between the two (faults.iapBlankCal: erased on both); the second SoC's loader leaves a "Read" unanswered
// now and then. An Erase sent while a read is open fails as on the radio. Erase, then one acknowledged page after another
// and the checksum (iap.js write) put the image in that SoC's application area; the radio then stays in update mode.
// faults.iapRate: the loader's UART at that rate, so a cable far from it garbles and loses bytes (IAP_CLEAN). Outside
// update mode the radio answers the same read in full for the main SoC (its NAND). unplug() and plug() pull the cable
// out and put it back: the page's stream is lost, as a real port's is, and a new one is offered.
//
// The stock firmware and codec here are random bytes shaped like the real ones: no vendor code is in RadioFoundry.

import { concat, crc32, le32, sha256, sleep, u32le } from "./bytes.js";
import { CMD, frame, parseFrames } from "./link.js";
import { ACK, CAN, CRC_REQ, STX, EOT, START, ABORT, BLOCK, HEADER_BLOCK, xmodem } from "./bfloader.js";
import { encodeBlock } from "./lz4.js";
import { BRIDGE_EXIT, OP_PASS, RX2_HELLO, RX2_HELLO_REQ, RX2_STUB, RX2_STUB_MAGIC, rx2Frame, CRASH_BOOT_SOFT, CRASH_SOFT_MARK, STUB_MAGIC, SSI_PROG, SYS_SOFT_RSTN, TIMER2_VALUE, WDT_EN, ROM_FLAG, hasRomFlag, UCFG_UART, CABLE_UARTS } from "./stub.js";
import { HIJACK, STUB_WINDOW, BUILDS, FLASH_BASE, buildTail, seriesOf } from "./usmart.js";
import { rng, randomBytes } from "./fake.js";
import { sigBytes } from "./c7000.js";

const IO_DIPLEX0 = 0x11000034, SECTOR = 4096, OK = 0x05, BADSUM = 0x0A, BADOP = 0x0B;
const sum8 = (b) => b.reduce((a, x) => (a + x) & 0xFF, 0);
const be32 = (n) => new Uint8Array([(n >>> 24) & 0xFF, (n >>> 16) & 0xFF, (n >>> 8) & 0xFF, n & 0xFF]);
const u32be = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const RFOUNDRY_MARK = new TextEncoder().encode("RadioFoundry");
const LEGACY_MARK = new TextEncoder().encode("OpenDigitalRadio");

// A stock console's build from the board's first stock version ("909E.DBB.EARSAB.018" -> "018"), or null
const consoleBuild = (radio) => (radio?.flash.stock_console ? radio.flash.stock_versions[0]?.slice(-3) || null : null);
// A build by its number: the first BUILDS entry, the one whose console load is proven
const buildNamed = (name) => BUILDS.find((b) => b.name === name) || null;
// The version string a build's firmware writes at boot, with the variant code filled in ("909E.DBB.EARSAB.018"); a
// build without a RAM copy keeps its series' model code
const runtimeVersion = (build, variant) => {
	const [chip, model, word] = seriesOf(build).split(".");
	return `${chip}.${build.ram ? variant : model}.${word}.${build.name}`;
};

// A 256 MB SPI NAND that keeps only its used sectors: subarray() of a sector gives its bytes, or the one shared blank
// sector, so the simulated radio answers a whole-chip read without holding the chip
const BLANK_SECTOR = new Uint8Array(SECTOR).fill(0xFF);
const BLANK_CRC = crc32(BLANK_SECTOR);
// The update mode loader at another rate than the cable's (faults.iapRate): within IAP_CLEAN of it everything arrives
// whole; further off every IAP_GARBLE_EVERY-th byte to the host arrives garbled and every IAP_LOSE_EVERY-th byte to the
// radio is lost; beyond IAP_SILENT nothing gets through. A page left short ends the write after IAP_TIMEOUT_MS
const IAP_CLEAN = 0.025, IAP_SILENT = 0.06, IAP_GARBLE_EVERY = 9, IAP_LOSE_EVERY = 30000, IAP_TIMEOUT_MS = 7000;

class SparseNand {
	constructor(size = 0x10000000) {
		this.length = size;
		this.sectors = new Map();
	}
	set(data, at) {
		for (let o = 0; o < data.length; o += SECTOR) {
			const a = at + o, k = Math.floor(a / SECTOR);
			const sec = this.sectors.get(k) || BLANK_SECTOR.slice();
			sec.set(data.subarray(o, o + SECTOR - (a % SECTOR)), a % SECTOR);
			this.sectors.set(k, sec);
		}
	}
	subarray(a, b) {
		const sec = a % SECTOR === 0 && b - a === SECTOR ? this.sectors.get(a / SECTOR) : null;
		if (sec || (a % SECTOR === 0 && b - a === SECTOR)) return sec || BLANK_SECTOR;
		const out = new Uint8Array(b - a).fill(0xFF);
		for (let x = a; x < b; x += SECTOR - (x % SECTOR)) {
			const s = this.sectors.get(Math.floor(x / SECTOR));
			if (s) out.set(s.subarray(x % SECTOR, Math.min(SECTOR, x % SECTOR + b - x)), x - a);
		}
		return out;
	}
}

// What FakeC7000 needs to play a board, from its flasher data (radio: its radios.json entry): the name it reports, its
// codec, a small data memory when the stub reads none, its stock console, its Baofeng updater's ID and, for a board
// the boot ROM starts directly, the entry RadioFoundry's flag names
export function fakeC7000Options(radio, fb) {
	const b = fb.boards[radio.id];
	return { board: b.debuglink_names[0], codecId: b.codec.id, romEntry: fb.c7000.boards[radio.id].rom_entry ?? null,
		...(fb.c7000.boards[radio.id].data_flash === false ? { dataSize: 0x200000, nand: { calibration: fb.c7000.boards[radio.id].calibration } } : {}),
		usmart: consoleBuild(radio), iap: radio.flash.update_mode === "iap" ? {} : null,
		loaderId: radio.flash.update_mode === "baofeng" ? fb.c7000.boards[radio.id].bootloader_id : null };
}

// The radio side of the Baofeng updater (docs/spec/hardware-dm32.md 13.2), a port of tools/serial_loader.py's
// FakeBootloader: checks every step, the header CRC, each block's number (with the 0xFF -> 0x00 wrap), complement and
// CRC. send(bytes, delayMs) carries its answers to the host. A damaged block (18 18), a block number other than the next
// (no answer) and 41 end the transfer; the loader then waits for a new one (31). The rest of a block that doesn't come
// within restMs is given up, and what comes later is read as commands. Faults: corrupt, block numbers whose first transfer
// arrives damaged; silent, never answers; badStep2, a wrong answer at step 2; eraseMs, how long the
// erase takes before step 7's answer; onEnd(), the end of transfer acknowledged. After step 3 it ignores step 1 (0x52) and waits for step 4, until the radio is
// switched off (a new FakeBfLoader at the next power-on), as the radio does (hardware-dm32.md 13.2). onErase() and onBlock(k, data) (k from 0) let a radio model keep what is written.
const MENU = 11;
export class FakeBfLoader {
	constructor({ id, send, restMs = 0, corrupt = [], silent = false, badStep2 = false, eraseMs = 0, onErase = () => {}, onBlock = () => {}, onEnd = () => {} }) {
		this.magic = new TextEncoder().encode(id);
		this.send = send;
		this.corrupt = new Set(corrupt);
		this.silent = silent;
		this.badStep2 = badStep2;
		this.eraseMs = eraseMs;
		this.onErase = onErase;
		this.onBlock = onBlock;
		this.onEnd = onEnd;
		this.inbuf = new Uint8Array(0);
		this.state = 1;
		this.expectN = 1;
		this.blocks = [];
		this.header = null;
		this.restMs = restMs;
		this.refused = 0;
		this.restarts = 0;	// transfers started after one that failed
		this.stray = 0;		// bytes that were no command
		this.ignored = 0;	// step 1 bytes passed over after step 3
		this.done = false;
		this.errors = [];
	}

	feed(b) {
		if (this.silent) return;
		this.inbuf = concat(this.inbuf, b);
		while (this.step()) { /* each step takes what it can */ }
		clearTimeout(this.rest);
		if (this.state === 9 && this.restMs) this.rest = setTimeout(() => {
			this.inbuf = new Uint8Array(0);
			this.state = 8;
		}, this.restMs);
	}

	take(want) {
		if (this.inbuf.length < want.length || !want.every((x, i) => this.inbuf[i] === x)) return false;
		this.inbuf = this.inbuf.slice(want.length);
		return true;
	}

	step() {
		const s = this.state, ib = this.inbuf;
		if (!ib.length) return false;
		if (s === 4 && ib[0] === 0x52) {
			this.inbuf = ib.slice(1);
			this.ignored++;
			return true;
		}
		const fixed = { 1: [[0x52], [0x06]], 2: [[0x4D, 0, 0, 0, 1], [0x4D, 0x01, this.magic.length]], 3: [[0x06], [...this.magic]],
			4: [[0x45, 0, 0, 0, 0], [0x06]], 5: [[0x31], [0x43]], 6: [[0x01], [0x43]] };
		if (fixed[s]) {
			const [want, answer] = fixed[s];
			if (ib.length < want.length) return false;
			if (!this.take(want)) {
				this.errors.push(`step ${s}: got ${[...ib.subarray(0, want.length)].map((x) => x.toString(16)).join(" ")}`);
				this.inbuf = new Uint8Array(0);
				return false;
			}
			this.send(Uint8Array.from(s === 2 && this.badStep2 ? [0x4D, 0x01, 0x08] : answer));
			this.state++;
			return true;
		}
		if (s === 7) {
			if (ib.length < 2 + HEADER_BLOCK + 2) return false;
			const f = ib.slice(0, 2 + HEADER_BLOCK + 2);
			this.inbuf = ib.slice(f.length);
			const blk = f.subarray(2, 2 + HEADER_BLOCK);
			if (f[0] !== 0x00 || f[1] !== 0xFF || ((f.at(-2) << 8) | f.at(-1)) !== xmodem(blk)) {
				this.errors.push("header block");
				return this.end([CAN, CAN]);
			}
			const nul = blk.indexOf(0);
			const rest = blk.subarray(nul + 1);
			const end = rest.indexOf(0);
			this.header = [String.fromCharCode(...blk.subarray(0, nul)), Number(String.fromCharCode(...rest.subarray(0, end < 0 ? rest.length : end)))];
			this.blocks = [];
			this.expectN = 1;
			this.onErase();
			this.send(Uint8Array.of(ACK, CRC_REQ), this.eraseMs);
			this.state = 8;
			return true;
		}
		if (s === MENU) {	// no transfer open: only a new one's start is taken
			this.inbuf = ib.slice(1);
			if (ib[0] === START) {
				this.send(Uint8Array.of(CRC_REQ));
				this.state = 6;
				this.restarts++;
			}
			return true;
		}
		if (s === 8) {		// a transfer is open: 43 to any byte, then what the byte says
			const c = ib[0];
			this.inbuf = ib.slice(1);
			this.send(Uint8Array.of(CRC_REQ));
			if (c === STX) this.state = 9;
			else if (c === EOT) {
				this.done = true;
				this.state = 10;
				this.onEnd();
			} else if (c === ABORT) this.end([CAN, CAN]);
			else this.stray++;
			return true;
		}
		if (s === 9) {		// one data frame
			if (ib.length < 2 + BLOCK + 2) return false;
			const f = ib.slice(0, 2 + BLOCK + 2);
			this.inbuf = ib.slice(f.length);
			const n = f[0];
			if (this.corrupt.has(n)) {
				this.corrupt.delete(n);
				f[10] ^= 0x40;		// line noise on the first transfer
			}
			const data = f.subarray(2, 2 + BLOCK);
			this.state = 8;
			if (f[1] !== 0xFF - n) return true;		// dropped without an answer
			if (n !== (this.expectN & 0xFF)) return this.end([]);
			if (((f.at(-2) << 8) | f.at(-1)) !== xmodem(data)) {
				this.refused++;
				return this.end([CAN, CAN]);
			}
			this.onBlock(this.blocks.length, data.slice());
			this.blocks.push(data.slice());
			this.expectN++;
			this.send(Uint8Array.of(ACK));
			return true;
		}
		this.inbuf = new Uint8Array(0);
		return false;
	}

	// The transfer is over: back to waiting for a new one
	end(answer) {
		if (answer.length) this.send(Uint8Array.from(answer));
		this.state = MENU;
		return true;
	}

	image() {
		return this.header ? concat(...this.blocks).subarray(0, this.header[1]) : new Uint8Array(0);
	}
}

// A synthetic stock program flash for a board: bootloader, firmware, the codec at made-up addresses, and the c7000
// config changed so its profile matches them. A board the boot ROM starts directly (rom_entry) has no bootloader: the
// boot ROM's flag at 0 names STOCK_ENTRY, where its original firmware starts (0x1000 to 0x78000, over the start of the
// application area). radio (its radios.json entry, optional) adds what its original firmware starts with: the first
// stage signature the vendor loader checks, and a stock console's version string. Returns
// {c, progmem, codec: {code, tables}}.
export const STOCK_ENTRY = 0x03001000;
export async function c7000Simulation(cReal, boardId, seed = 7000, radio = null) {
	const c = structuredClone(cReal);
	const r = rng(seed);
	const progmem = new Uint8Array(c.boards[boardId].progmem_size || c.progmem_size).fill(0xFF);
	const direct = (c.boards[boardId].rom_entry ?? null) !== null;
	if (direct) {
		progmem.set(concat(ROM_FLAG, le32(STOCK_ENTRY)), 0);
		progmem.set(randomBytes(r, 0x77000).map((b) => (b < 120 ? b : 0)), STOCK_ENTRY - FLASH_BASE);
	} else {
		progmem.set(randomBytes(r, 0xA000), 0);					// bootloader, with its ID
		progmem.set(new TextEncoder().encode(c.boards[boardId].bootloader_id || ""), 0x5000);
		const fwLen = 0xC0000;
		progmem.set(randomBytes(r, fwLen).map((b) => (b < 120 ? b : 0)), c.app_start);	// firmware-like
	}
	// a board without a codec map yet (in bring-up) borrows another board's profile: the simulation makes its own codec
	const real = c.profiles.find((p) => p.board === boardId) ?? { ...c.profiles[0], board: boardId, name: boardId };
	const code = randomBytes(r, real.code_len);
	code.set(sigBytes(c), 0);
	code.set(le32(real.run + 0x100), 0x40);		// one address word inside the code, which the map lists
	const tables = randomBytes(r, real.tables_len);
	const [codeAt, tabAt] = direct ? [0x50000, 0x30000] : [0xA4000, 0x6A000];
	progmem.set(code, codeAt);
	progmem.set(tables, tabAt);
	const fs = radio?.flash.bl2;
	if (fs) progmem.set(fs.head.match(/../g).map((x) => parseInt(x, 16)), c.app_start);	// the entry the loader checks
	const build = buildNamed(consoleBuild(radio));
	if (build) {	// the version string the console's build check reads: "EARSAB.<build>" just after the build's word, with
			// the placeholder where the firmware writes the variant into its RAM copy
		const version = runtimeVersion(build, "D6x");
		progmem.set(new TextEncoder().encode(`${version}\0Jan 21 2025\0`), build.at - FLASH_BASE + 1 - version.indexOf(buildTail(build)));
	}
	c.profiles = c.profiles.filter((p) => p.board !== boardId);
	c.profiles.push({ ...real, name: `simulated ${real.name}`, code_sha256: await sha256(code), tables_sha256: await sha256(tables),
		tables_head_crc: crc32(tables.subarray(0, 64)), stock_file: null });
	// its codec map (docs/spec/codec-placement.md), as a real build has one
	const id = `sim-${boardId}`;
	c.codec_maps = { ...(c.codec_maps || {}), [id]: { format: "rfoundry-codec-map/1", profile: id, board: boardId, isa: "csky",
		code: { flash: 0, len: code.length, run: real.run, sha256: await sha256(code) }, entries: {},
		self_refs: [{ off: 0x40, value: real.run + 0x100 }], table_refs: [], objects: [], groups: [], outside_refs: [] } };
	return { c, progmem, codec: { code, tables, codeAt, tabAt } };
}

export class FakeC7000 {
	// firmware: "stock" | "rfoundry" (with stub entry) | "rfoundry-nostub"; speed: how many times faster than a real cable
	// nand: the data bus holds an SPI NAND (a sparse 256 MB chip with a few used areas) instead of the data flash, and
	// nand.calibration ({progmem, nand, magic}, the board profile's) where its two calibration copies go
	constructor({ progmem, dataSize = 0x1000000, board = "DM-1801 Pro", codecId = "dm1801pro-049", stubEntry = true, speed = 1,
		romWindow = 400, bootTime = 1500, faults = {}, stubSpan = [0x17000, 0x18000], usmart = null, loaderId = null,
		rx2 = false, nand = null, stubWrite = true, stubPass = true, variant = "DBB", romEntry = null, iap = null, clock = 24e6, support = null } = {}) {
		this.clock = clock;			// the APB clock, which timer 2 counts
		this.rx2 = rx2;
		this.iap = iap;				// the serial IAP update mode: {} (state "iap", iapSoc "A" or "B")
		this.stubPass = stubWrite && stubPass;	// protocol 8: op 0x0F (PASS)
		// a radio the boot ROM starts directly: it runs what the flag at flash 0 names (RadioFoundry's entry: the
		// application area; any other: the original firmware; no flag: nothing), and the flag sector may be written
		this.romEntry = romEntry;
		this.stubWrite = stubWrite;		// the universal stub is protocol 7, with op 0x0E (WRITE); false: protocol 6
		this.usmart = usmart;			// a stock firmware build with the USMART console ("018")
		this.variant = variant;			// the hardware code the stock firmware reports ("DBB", "D6T")
		this.cmdRec = 0x0300E9D8;		// what the console's hijack word holds at boot: its command handler
		this.support = support;			// the support info RadioFoundry answers ("hw.board=..." lines); null: a build without it
		this.build = null;			// the BUILDS entry it runs, when not the first of its number
		this.loaderId = loaderId;		// the Baofeng updater's ID ("BFUV32-V2"), or null: no such loader
		this.ram = new Map();			// the console's view of RAM: words written since power-on
		this.frames = [];			// every console frame received, as text
		this.stubSpan = stubSpan;		// the RAM span RadioFoundry offers in STUB INFO (the DB25-D's DMR builds: 0x1D000, 0x12000)
		this.wire = [];		// frames on their way to the host (send)
		this.stubCfg = { board: 0, flags: 0 };	// what the universal stub was configured with (CONFIG, op 0x0D)
		this.configs = [];
		this.progmem = progmem;
		this.q128 = new Uint8Array(dataSize).fill(0xFF);
		this.q128.set(randomBytes(rng(5), 0x40000), 0x1000);
		// the stock codeplug's pages carry their logical ID in the last byte; the calibration is ID 2, at 0x7C000 as on
		// the DM-1801 Pro examined (hardware-dm1801pro.md 6.4)
		for (let p = 0x1000; p < 0x41000; p += 0x1000) this.q128[p + 0xFFF] = 0x10 + (p >> 12);
		this.q128.set(randomBytes(rng(6), 0xFFF), 0x7C000);
		this.q128[0x7CFFF] = 2;
		this.nand = null;
		this.nandPage = 0;	// the NAND page in the chip's cache (0x13)
		if (nand) {
			this.nand = new SparseNand();
			this.nand.set(randomBytes(rng(7), 0x10000), 0x40000);
			this.nand.set(randomBytes(rng(8), 0x30000), 0x1100000);
			const cal = nand.calibration;
			if (cal) {
				const page = concat(new TextEncoder().encode(cal.magic), randomBytes(rng(9), 0x800 - cal.magic.length));
				this.nand.set(page, cal.nand);
				this.progmem.set(page, cal.progmem);
			}
		}
		this.boardName = board;
		this.codecId = codecId;
		this.stubEntry = stubEntry;
		this.speed = speed;
		this.romWindow = romWindow;
		this.bootTime = bootTime;
		// flip: chance per stub frame of a damaged byte; misplace: sector addresses whose record, once, carries the next
		// sector's data (as a record left over from an earlier request would); silentAfterReset: after the stub's soft
		// reset RadioFoundry runs but its host link stays silent until a power cycle, as on the real radios (dm32-bringup.md);
		// romEcho: the cable sends every byte the host writes to the boot ROM back to it, ahead of the ROM's answer;
		// romNak: the boot ROM answers the load's frames with something other than its acknowledgement; romAckHigh: its acks
		// arrive with bit 7 set in bytes 0 and 2 (a UART 5 % fast); slowCable: ms the
		// cable takes to carry what the host writes (longer than romWindow: the answer to the greeting comes too late);
		// deafCable: nothing the host writes reaches the radio, while the radio is heard (a cable that holds the line);
		// badWrite: how many of the next WRITEs (op 0x0E) leave a bit wrong in their sector; writeStatus: the status every
		// WRITE answers instead (0x0F write protected, 0x0C flash busy too long), 0 = none; probeDamage: how many of the
		// link check's frames (op 0x0E, flag 0x80) arrive damaged (the stub answers BADSUM); lostHellos: which of the next HELLOs get no answer (true, false, ...);
		// passStatus: what the next PASS requests get instead of a pass: a status, or null for no answer;
		// stall: for how long (ms) the line goes silent in the middle of each next frame over 1000 bytes;
		// resetDamage: how many of the next requests to restart arrive damaged (answered with resetStatus, or not at all with resetSilent)
		this.iapLost = 0;
		this.iapGarbled = 0;
		this.faults = { iapRate: 0, flip: 0, misplace: [], silentAfterReset: false, romEcho: false, romNak: false, romAckHigh: false, slowCable: 0, deafCable: false, badWrite: 0,
			writeStatus: 0, nandEcc: [], iapBlankCal: false, probeDamage: 0, lostHellos: [], passStatus: [], stall: [], resetDamage: 0, ...faults };
		this.rand = rng(11);
		this.state = "off";		// off | rom | booting | firmware | stub | bfloader
		this.inb = new Uint8Array(0);
		this.loaded = new Uint8Array(0);
		this.wel = false;
		this.led = "off";
		this.events = [];
		this.ledPins = new Set();	// every GPIO a stub drove as an LED (255: none)
		this.writes = 0;
		this.stream = this.makeStream();
	}

	firmware() {
		if (this.fwKind) return this.fwKind;
		if (this.romEntry !== null && !hasRomFlag(this.progmem)) return (this.fwKind = "empty");
		if (this.romEntry !== null && u32le(this.progmem, 4) !== this.romEntry) return (this.fwKind = "stock");
		const app = this.progmem.subarray(0xC000, 0xE8000);
		let kind = "stock";
		if (app.subarray(0, 64).every((b) => b === 0xFF)) kind = "empty";
		else for (let i = 0; i + RFOUNDRY_MARK.length < app.length; i++)
			if ([RFOUNDRY_MARK, LEGACY_MARK].some((m) => app[i] === m[0] && m.every((b, k) => app[i + k] === b))) { kind = "rfoundry"; break; }
		return (this.fwKind = kind);
	}

	codecReport() {
		const s = this.progmem.subarray(0xE8000);
		return u32le(s, 0) === 0x43524444 ? this.codecId : "absent";
	}

	// ---- the cable: what the radio sends reaches the host at the cable's speed
	makeStream() {
		const radio = this;
		const s = {
			buf: new Uint8Array(0), closed: false, baud: 115200, passHome: null,
			// the radio's UARTs don't follow: the rate is recorded for the tests (the PASS rate, stub.js passTo)
			async setBaud(b) { s.baud = b; radio.events.push(`baud ${b}`); },
			clear() { s.buf = new Uint8Array(0); },
			take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
			async write(data) {
				let d = data.slice();
				if (radio.faults.deafCable) return;
				const off = radio.iapOff();
				if (off > IAP_SILENT) return;
				// bytes framed too far off: now and then one lost
				if (off > IAP_CLEAN) d = d.filter(() => ++radio.iapLost % IAP_LOSE_EVERY !== 0);
				if (radio.faults.slowCable) setTimeout(() => radio.receive(d), radio.faults.slowCable);
				else radio.receive(d);
			},
			async close() { s.closed = true; },
		};
		return s;
	}

	// Each reply arrives when a cable at 115200 baud (times speed) would have carried it, in order
	send(bytes) {
		const s = this.stream, now = performance.now();
		const off = this.iapOff();
		if (off > IAP_SILENT) return;
		if (off > IAP_CLEAN) bytes = bytes.map((b) => (++this.iapGarbled % IAP_GARBLE_EVERY ? b : b ^ 0x5A));
		if (bytes.length > 1000 && this.faults.stall.length) {	// the first half, then nothing for that long, then the rest
			const ms = this.faults.stall.shift(), half = bytes.length >> 1;
			this.send(bytes.slice(0, half));
			this.wireFree += ms;
			return this.send(bytes.slice(half));
		}
		this.wireFree = Math.max(now, this.wireFree || 0) + (bytes.length * 1000) / (11520 * this.speed);
		// each timer delivers the oldest frame: on a busy computer two timers can run in the wrong order, a cable can't
		this.wire.push([this.gen, bytes]);
		setTimeout(() => {
			const [gen, b] = this.wire.shift();
			if (!s.closed && this.gen === gen && this.state !== "off") s.buf = concat(s.buf, b);
		}, Math.max(0, this.wireFree - now));
	}

	stop() {
		this.stream.closed = true;
	}

	// How far the cable's rate is from the update mode loader's (faults.iapRate, its UART's real rate), as a share; 0 outside
	// update mode or with no rate set
	iapOff() {
		const r = this.faults.iapRate;
		return r && this.state === "iap" ? Math.abs(this.stream.baud / r - 1) : 0;
	}

	// ---- power and resets
	// keys: the update mode keys held while switching on (a radio with the Baofeng updater enters it after the boot ROM)
	powerOn({ keys = false } = {}) {
		if (this.cablePower) {
			this.cablePower = false;
			this.state = "off";
		}
		if (this.state !== "off") return;
		this.keysHeld = keys;
		this.boot();
	}

	// The radio switched off, on a cable that powers it a little through its data line (#1802): its boot ROM greets,
	// starts the firmware when no answer comes and greets again, and restarts at the first block of a load, over and
	// over until the radio is switched on (powerOn)
	poweredByCable(period = 300) {
		this.cablePower = true;
		this.cableBoot(period);
	}

	cableBoot(period) {
		if (!this.cablePower || this.stream.closed) return;
		this.state = "rom";
		this.inb = new Uint8Array(0);
		this.cableBoots = (this.cableBoots || 0) + 1;
		const gen = (this.gen = (this.gen || 0) + 1);
		this.send(new Uint8Array([0x02, 0x24, 0x00, 0x03]));
		setTimeout(() => {
			if (this.gen !== gen || this.state !== "rom") return;
			this.send(new Uint8Array([0x00, 0x10, 0x00, 0x03]));
			this.state = "off";
			setTimeout(() => this.gen === gen && this.cableBoot(period), period / this.speed);
		}, this.romWindow);
	}

	powerOff() {
		this.secondIn = null;
		this.cablePower = false;
		this.state = "off";
		this.bridgeUp = false;
		this.passUp = false;
		this.softReset = false;
		this.led = "off";
		this.gen = (this.gen || 0) + 1;
		this.events.push("off");
	}

	// the second SoC's flash in place of the first's (on), or back (off)
	swapSecond(on) {
		if (!this.rx2?.progmem || !!this.onSecond === on) return;
		[this.progmem, this.rx2.progmem] = [this.rx2.progmem, this.progmem];
		this.onSecond = on;
		this.fwKind = null;
	}

	boot() {
		this.swapSecond(false);
		this.onB = false;
		this.state = "rom";
		this.ram = new Map();
		this.flashRead = false;			// the stock firmware answered an identify and waits for the read to go on
		this.fwKind = null;
		this.inb = new Uint8Array(0);
		this.loaded = new Uint8Array(0);
		this.events.push("rom");
		const gen = (this.gen = (this.gen || 0) + 1);
		this.send(new Uint8Array([0x02, 0x24, 0x00, 0x03]));
		setTimeout(() => {
			if (this.gen !== gen || this.state !== "rom") return;
			if (this.keysHeld && this.loaderId && !this.softReset) return this.updateMode();
			if (this.iap && !this.softReset && (this.keysHeld || this.firmware() === "empty")) return this.iapEnter("A");
			// no answer came: the ROM stops waiting, and says what it starts (the address its flash names, or the loader)
			this.send(this.romEntry !== null && hasRomFlag(this.progmem) ? this.progmem.slice(4, 8) : new Uint8Array([0x00, 0x10, 0x00, 0x03]));
			this.state = "booting";
			setTimeout(() => {
				if (this.gen !== gen || this.state !== "booting") return;
				this.state = "firmware";
				this.events.push(`firmware ${this.firmware()}`);
			}, this.bootTime / this.speed);
		}, this.romWindow);
	}

	// The Baofeng updater: its erase and writes go to the program flash model (the loader below 0xC000 is never written).
	// After the end of transfer the radio starts what was written by itself, its link up (hardware-dm32.md 13.2)
	updateMode() {
		this.state = "bfloader";
		this.inb = new Uint8Array(0);
		this.events.push("update mode");
		const app = 0xC000, end = this.progmem.length;
		this.bf = new FakeBfLoader({ id: this.loaderId, eraseMs: 12600 / this.speed, send: (b, ms = 0) => (ms ? setTimeout(() => this.send(b), ms) : this.send(b)),
			onErase: () => {
				this.progmem.fill(0xFF, app, end);
				this.fwKind = null;
				this.events.push("erase");
			},
			onBlock: (k, data) => {
				const at = app + k * BLOCK;
				if (at < end) this.progmem.set(data.subarray(0, Math.min(BLOCK, end - at)), at);
				this.writes++;
			},
			onEnd: () => setTimeout(() => {
				if (this.state !== "bfloader") return;
				this.keysHeld = false;
				this.softReset = false;
				this.events.push("restart");
				this.boot();
			}, 100 / this.speed) });
	}

	// ---- what arrives from the host
	receive(data) {
		const now = performance.now(), gap = now - (this.lastRx ?? -Infinity);
		this.lastRx = now;
		if (this.exitPending) {			// more came within 2 ms: the 4 bytes were not a burst of their own
			clearTimeout(this.exitPending);
			this.exitPending = null;
		}
		if ((this.bridgeUp || this.passUp) && gap >= 2 && data.length === BRIDGE_EXIT.length && BRIDGE_EXIT.every((b, i) => data[i] === b)) {
			if (this.faults.exitsLost > 0) return void this.faults.exitsLost--;	// the cable lost it
			this.exitPending = setTimeout(() => {
				this.exitPending = null;
				if (this.passUp) this.endPass();
				else this.endBridge();
			}, 2);
			return;
		}
		if (this.state === "off" || this.state === "booting") return;
		if (this.state === "bfloader") return this.bf.feed(data);
		if (this.state === "iap") {
			this.inb = concat(this.inb, data);
			while (this.iapFeed());
			// a page that stays short: the loader gives up on the write and waits for a new Erase
			if (this.iapPhase === "pages" && this.inb.length) {
				clearTimeout(this.iapTimer);
				const gen = this.gen;
				this.iapTimer = setTimeout(() => {
					if (this.gen !== gen || this.state !== "iap" || this.iapPhase !== "pages" || !this.inb.length) return;
					this.inb = new Uint8Array(0);
					this.iapPhase = null;
					this.events.push("iap timeout");
					this.send(new TextEncoder().encode("TimeOut!ChecksumI\0\0\0\0Flash operation fail!\r\n"));
				}, IAP_TIMEOUT_MS / this.speed);
			}
			return;
		}
		if (this.state === "firmware" && this.softReset && this.faults.silentAfterReset) return;
		if (this.faults.romEcho && (this.state === "rom" || this.state === "romload")) this.send(data.slice());
		this.inb = concat(this.inb, data);
		for (;;) {
			const used = this.state === "rom" || this.state === "romload" ? this.rom() : this.state === "stub" ? this.stub() : this.state === "passed" ? this.passed()
				: this.state === "firmware" ? (this.usmart && this.firmware() === "stock" ? this.console() : this.rfoundry()) : 0;
			if (!used) break;
		}
	}

	rom() {
		const ib = this.inb;
		if (ib.length < 4) return 0;
		if (ib[0] === 0x02 && ib[1] === 0x14 && ib[2] === 0 && ib[3] === 3) {
			// the first answer starts the load; one more after it is NAKed, as on the radio (hardware-dm32.md 13.3)
			if (this.state === "romload") this.send(new Uint8Array([0x02, BADSUM, 0x00, 0x03]));
			this.state = "romload";
			this.inb = ib.slice(4);
			return 1;
		}
		if (this.state !== "romload") {
			this.inb = ib.slice(1);
			return 1;
		}
		const op = ib[1], n = { 0x18: 4 + 8 + 256, 0x1B: 8 }[op];
		if (!n) {
			this.inb = new Uint8Array(0);
			return 0;
		}
		if (ib.length < n) return 0;
		const payload = ib.slice(4, n);
		this.inb = ib.slice(n);
		if (sum8(payload) !== ib[2]) return 1;
		if (this.cablePower) {			// too little power for the load: the ROM starts again
			this.cableBoot(300);
			return 0;
		}
		if (op === 0x18) {			// each block goes to its address: a repeated one lands where it was
			if (!this.loaded.length) this.romBase = u32be(payload, 0);
			const at = u32be(payload, 0) - this.romBase;
			this.loaded = concat(this.loaded.subarray(0, at), payload.subarray(8), this.loaded.subarray(at + payload.length - 8));
		}
		else this.startStub("stub (boot ROM)");
		this.send(new Uint8Array(this.faults.romNak ? [0x02, 0x0A, 0x00, 0x03]
			: this.faults.romAckHigh ? [0x82, 0x05, 0x80, 0x03] : [0x02, 0x05, 0x00, 0x03]));
		return 1;
	}

	rfoundry() {
		const fw = this.firmware();
		const f = parseFrames(this.inb)[0];
		if (!f) {
			if (this.inb.length > 4096) this.inb = new Uint8Array(0);
			return 0;
		}
		this.inb = this.inb.slice(f.end);
		if (fw !== "rfoundry") return 1;			// stock firmware doesn't speak the debug link
		const reply = (st, p = new Uint8Array(0)) => this.send(frame(f.cmd | 0x80, f.seq, concat(new Uint8Array([st]), p)));
		if (f.cmd === 0x02) {
			reply(0, new TextEncoder().encode(`proto=1\ngit=sim1234\nboard=${this.boardName}\nfeatures=FM,DMR\ncodec=${this.codecReport()}\npreset=full\noff=\n`));
		} else if (f.cmd === 0x1A) {
			if (!this.stubEntry) return reply(3), 1;
			const p = f.payload, op = p[0];
			if (op === 0) reply(0, concat(le32(STUB_MAGIC), le32(this.stubSpan[0]), le32(this.stubSpan[1]), new Uint8Array([59, 0, 0]), le32(this.loaded.length)));
			else if (op === 1) {
				this.total = u32le(p, 5);
				this.crc = u32le(p, 9);
				this.loaded = new Uint8Array(this.total);
				reply(0, le32(0));
			} else if (op === 2) {
				this.loaded.set(p.subarray(5), u32le(p, 1));
				reply(0, le32(u32le(p, 1) + p.length - 5));
			} else if (op === 3) {
				if (crc32(this.loaded) !== this.crc) return reply(4), 1;
				reply(0);
				setTimeout(() => this.startStub("stub (from RadioFoundry)"), 100);
			}
		} else if (f.cmd === CMD.SUPPORT && this.support !== null && f.payload[0] === 0) {
			reply(0, new TextEncoder().encode(this.support));
		} else if (f.cmd === 0x1E && this.rx2) {
			const p = f.payload;
			if (p[0] === 0) return reply(0, new Uint8Array([this.rx2.stock ? 0x0D : 0x0F])), 1;	// present, (up), bridge, restart
			if (p.length !== 5 || u32le(p, 1) !== 0x47445242) return reply(7), 1;
			reply(0);
			if (p[0] === 1) this.bridgeUp = true;
			if (p[0] === 1 && !this.rx2.stock) setTimeout(() => {				// the second SoC's BL2, through the bridge
				this.swapSecond(true);
				this.state = "rom";
				this.inb = new Uint8Array(0);
				this.loaded = new Uint8Array(0);
				this.events.push("bridge");
				this.onB = true;		// what answers on the cable is the second SoC, until the first restarts
				this.send(new Uint8Array([0x02, 0x24, 0x00, 0x03]));
			}, 100);
		} else reply(3);
		return 1;
	}

	// The exit sequence: the first SoC restarts at once (unless the second SoC's reset brought it back already)
	endBridge() {
		this.bridgeUp = false;
		this.events.push("bridge exit");
		if (!this.onB || this.state === "off") return;
		this.boot();
	}

	// The second SoC's RadioFoundry behind the first SoC's PASS: the rx2 STUB frame starts its BL2. Nothing gets
	// through with the UART's pins not routed, or to a second SoC without RadioFoundry
	passed() {
		const ib = this.inb, want = rx2Frame(RX2_STUB, 0, le32(RX2_STUB_MAGIC)), hello = rx2Frame(RX2_HELLO_REQ, 0, new Uint8Array(0));
		if (hello.every((b, i) => b === ib[i])) {	// RadioFoundry on the second SoC answers
			this.inb = ib.slice(hello.length);
			if (!this.rx2.stock) this.send(rx2Frame(RX2_HELLO, 0, new Uint8Array([1, 0x03, 0x41])));
			return 1;
		}
		const at = ib.findIndex((b, i) => b === 0xA5 && ib[i + 1] === 0x5A);
		if (at < 0 || ib.length < at + want.length) return 0;
		const f = ib.slice(at, at + want.length);
		this.inb = ib.slice(at + want.length);
		const routed = ((this.ram.get(IO_DIPLEX0) || 0) & 0x6000) === 0x6000;
		if (!routed || this.rx2.stock || !rx2Frame(RX2_STUB, f[4], le32(RX2_STUB_MAGIC)).every((b, i) => b === f[i])) return 1;
		setTimeout(() => {
			if (!this.passUp) return;
			this.state = "rom";
			this.inb = new Uint8Array(0);
			this.loaded = new Uint8Array(0);
			this.events.push("BL2 (second SoC)");
			this.send(new Uint8Array([0x02, 0x24, 0x00, 0x03]));
		}, 100);
		return 1;
	}

	// The exit sequence during PASS: the first SoC's stub has the cable again
	endPass() {
		this.passUp = false;
		// the second SoC keeps what it was in: its stub, or its BL2, which greets again or waits for blocks once it took an answer
		this.secondIn = ["stub", "romload", "rom"].includes(this.state) ? [this.state, this.loaded, this.stubCfg] : null;
		this.events.push("pass exit");
		if (this.state === "off") return;
		this.swapSecond(false);
		[this.loaded, this.stubCfg] = this.passSaved;
		this.state = "stub";
		this.led = "slow";
		this.inb = new Uint8Array(0);
		if (this.faults.exitReplyLost > 0) this.faults.exitReplyLost--;
		else this.reply(OK, new Uint8Array([1]));
	}

	// The debug console: "@AT=", the text, CR LF (the newer builds take any byte for the "="). The reply, then the
	// application's own log line. With the hijack word pointing at the window, any frame but "01" and "DMRCALL" starts what is there.
	console() {
		const text = String.fromCharCode(...this.inb);
		const fr = text.indexOf("Flash Read ");
		if (fr >= 0) {
			if (text.length < fr + 19) return 0;
			const addr = u32be(this.inb, fr + 11), count = u32be(this.inb, fr + 15);
			this.inb = this.inb.slice(fr + 19);
			this.flashRead = true;
			this.rd = { addr, left: count, soc: "A", loader: false };
			const build = buildNamed(this.usmart);
			this.events.push("identify");
			this.send(new TextEncoder().encode("  Read_2M_\0\0\x03\0\x0e\0P\x008\0\x01\0" + runtimeVersion(build, this.variant) + "\0Jan 21 2025\0\0\x0011:20:46\0+DRS-300UV+136-480MHZ+"));
			return 1;
		}
		if (this.rd && text.startsWith("Read")) {
			this.inb = this.inb.slice(4);
			this.readStep();
			return 1;
		}
		const at = text.indexOf("@AT");
		if (at < 0) {
			this.inb = this.inb.slice(Math.max(0, this.inb.length - 2));
			return 0;
		}
		const end = text.indexOf("\r\n", at + 4);
		if (end < 0) return 0;
		const cmd = text.slice(at + 4, end);
		this.inb = this.inb.slice(end + 2);
		this.frames.push(cmd);
		if (this.flashRead || this.faults.consoleSilent) return 1;
		const build = this.build || buildNamed(this.usmart);
		if (text[at + 3] !== "=" && build?.date < "2024-09") return 1;
		if (text[at + 3] !== " " && this.faults.consoleSpaceOnly) return 1;
		const H = (n) => n.toString(16).toUpperCase();
		const [load, size] = this.build?.window || STUB_WINDOW, hijack = this.build?.hijack || HIJACK;
		if (cmd !== "01" && cmd !== "DMRCALL" && this.ram.get(hijack) === load) {
			let top = 0;
			for (const a of this.ram.keys()) if (a >= load && a < load + size) top = Math.max(top, a + 4 - load);
			this.loaded = new Uint8Array(top);
			for (let o = 0; o < top; o += 4) this.loaded.set(le32(this.ram.get(load + o) || 0), o);
			this.startStub("stub (debug console)");
			return 1;
		}
		let m = /^read_addr\((0x[0-9a-f]+)\)$/.exec(cmd);
		let out = null;
		if (m) {
			const a = Number(m[1]);
			const off = a - 0x03000000;
			const v = off >= 0 && off + 4 <= this.progmem.length ? u32le(this.progmem, off)
				: this.ram.get(a) ?? (a === (this.build?.hijack || HIJACK) ? this.cmdRec : this.versionWord(a));
			out = `\r\nread_addr(0X${H(a)})=0X${H(v)};`;
		} else if ((m = /^write_addr\((0x[0-9a-f]+),(0x[0-9a-f]+)\)$/.exec(cmd))) {
			const a = Number(m[1]), v = Number(m[2]) >>> 0;
			if (a >= 0x03000000 && a < 0x04000000) throw new Error("simulated radio: a console write reached the program flash");
			this.ram.set(a, v);
			out = `\r\nwrite_addr(0X${H(a)},0X${H(v)});`;
		}
		if (out) this.send(new TextEncoder().encode(`${out}\r\nclose slot.\r\nu8PassWord 0 u8EncLevel 0 u8Enc0\r\n`));
		return 1;
	}

	// The stub starts: a universal one drives the LED pins its parameter block names (0xA8, 0xAC) from its first
	// instruction, before CONFIG; ledPins keeps every pin a stub drove as an LED since this radio was made
	startStub(event) {
		this.stubCfg = { board: 0, flags: 0 };	// no CONFIG yet
		this.state = "stub";
		this.led = "slow";
		this.events.push(event);
		if (this.loaded.length >= 0xC0 && String.fromCharCode(...this.loaded.subarray(0x80, 0x84)) === "UCFG")
			for (const o of [0xA8, 0xAC]) this.ledPins.add(u32le(this.loaded, o));
	}

	// ---- the serial IAP update mode
	iapEnter(soc) {
		this.state = "iap";
		this.iapSoc = soc;
		this.rd = null;
		this.iapPhase = "ready";
		this.inb = new Uint8Array(0);
		this.events.push(`update mode ${soc}`);
	}

	// A long press of SK1 in update mode: the other SoC's loader, about 1.5 s later; a write under way stops. A loader
	// that gets requests during the press doesn't see it (seen on the radio): nothing changes
	holdSk1() {
		if (this.state !== "iap" || !this.rx2) return;
		const gen = this.gen, pressed = Date.now();
		setTimeout(() => {
			if (this.gen !== gen || this.state !== "iap") return;
			if (this.iapRequestAt > pressed || this.rd) {
				this.events.push("SK1 not seen: the loader was answering");
				return;
			}
			this.iapEnter(this.iapSoc === "A" ? "B" : "A");
		}, 1500 / this.speed);
	}

	// What the screen shows, for the practice controls
	screen() {
		if (this.state === "off") return "off";
		if (this.state === "iap") return this.iapPhase === "erase" ? `IAP_${this.iapSoc} erasing` : this.iapPhase === "pages" ? `IAP_${this.iapSoc} writing`
			: this.iapDone ? `IAP_${this.iapSoc} Rec Done!` : `IAP_${this.iapSoc}`;
		if (this.state === "firmware") return this.firmware() === "rfoundry" ? "RadioFoundry" : this.firmware() === "empty" ? "blank" : "original firmware";
		return this.state;
	}

	// The program flash of a SoC: the main one's, or the second's (rx2.progmem)
	socFlash(soc) {
		return soc === "A" ? this.progmem : this.rx2.progmem;
	}

	// One 2 KB NAND page of a SoC as its loader reads it: the same at 0 on both, the calibration pages (0x280000 up) its
	// own, the page between them erased
	iapPage(soc, addr) {
		const seed = (n) => randomBytes(rng(n), 0x800);
		if (addr === 0) return seed(500);
		if (addr >= 0x280000 && addr < 0x2E0000) {
			if (this.faults.iapBlankCal || addr === 0x2A0000) return new Uint8Array(0x800).fill(0xFF);
			const page = seed((soc === "A" ? 600 : 700) + (addr >> 17));
			if (addr === 0x280000) page.set(new TextEncoder().encode("TUNE"), 0);
			return page;
		}
		return seed((addr >>> 11) ^ (soc === "A" ? 0x1111 : 0x2222));
	}

	// The read's next "Read": a page while one is left, then ChecksumR (and IAPReady from a loader)
	readStep() {
		const r = this.rd;
		if (r.left > 0) {
			r.page = this.iapPage(r.soc, r.addr);
			r.left--;
			this.send(r.page);
			return;
		}
		const sum = (r.page || []).reduce((a, b) => a + b, 0);
		this.send(concat(new TextEncoder().encode("ChecksumR"), be32(sum), new TextEncoder().encode(r.loader ? "IAPReady" : "")));
		this.rd = null;
	}

	iapFeed() {
		const ib = this.inb, enc = (x) => new TextEncoder().encode(x);
		if (ib.length) this.iapRequestAt = Date.now();
		if (this.iapPhase === "erase") {
			this.inb = new Uint8Array(0);
			return 0;
		}
		if (this.iapPhase === "pages") {
			if (ib.length < 0x800) return 0;
			const page = ib.slice(0, 0x800);
			this.inb = ib.slice(0x800);
			const w = this.iapWrite;
			this.socFlash(this.iapSoc).set(page.subarray(0, Math.max(0, Math.min(0x800, this.socFlash(this.iapSoc).length - (0xC000 + w.k * 0x800)))), 0xC000 + w.k * 0x800);
			for (const b of page) w.sum = (w.sum + b) >>> 0;
			w.k++;
			if (w.k < w.want) {
				this.send(enc("kyd"));
				return 1;
			}
			this.iapPhase = null;	// as on the radio: the loader answers requests again after a write
			this.iapDone = true;
			this.fwKind = null;
			if (this.iapSoc === "B") this.rx2.stock = !this.hasMark(this.rx2.progmem);
			this.events.push(`written ${this.iapSoc}`);
			this.send(concat(enc("ChecksumI"), be32(w.sum)));
			return 0;
		}
		const text = String.fromCharCode(...ib.subarray(0, 19));
		if (text.startsWith("Flash Read ")) {
			if (ib.length < 19) return 0;
			this.rd = { addr: u32be(ib, 11), left: u32be(ib, 15), soc: this.iapSoc, loader: true };
			this.inb = ib.slice(19);
			this.send(enc("  Read_2M_V1.08BZSRMar 28 202508:43:56"));
			return 1;
		}
		if (text.startsWith("Read")) {
			this.inb = ib.slice(4);
			// the second SoC's bytes go through the first: now and then a "Read" doesn't reach its loader
			this.lostReads = (this.lostReads || 0) + 1;
			if (this.rd && !(this.iapSoc === "B" && this.lostReads % 5 === 0)) this.readStep();
			return 1;
		}
		if (text.startsWith("Erase")) {
			if (ib.length < 19) return 0;
			this.inb = ib.slice(19);
			if (this.rd) {
				this.rd = null;
				this.send(enc("ChecksumR\0\0\0\0Flash operation fail!"));
				return 1;
			}
			const soc = this.iapSoc, gen = this.gen;
			this.iapWrite = { want: u32be(ib, 15) + 1, k: 0, sum: 0 };
			this.iapPhase = "erase";
			this.iapDone = false;
			this.send(enc("  IAPV1.08BZSRMar 28 202508:43:56"));
			const flash = this.socFlash(soc);
			flash.fill(0xFF, 0xC000, Math.min(flash.length, 0x1FD000));
			if (soc === "A") this.fwKind = null;
			else this.rx2.stock = true;
			setTimeout(() => {
				if (this.gen !== gen || this.state !== "iap" || this.iapSoc !== soc) return;
				this.iapPhase = "pages";
				this.send(enc("Erase ok\r\n"));
			}, 30000 / this.speed);
			return 1;
		}
		if (!ib.length) return 0;
		this.inb = ib.slice(1);
		return 1;
	}

	hasMark(flash) {
		const app = flash.subarray(0xC000, 0xE8000);
		for (let i = 0; i + RFOUNDRY_MARK.length < app.length; i++)
			if (app[i] === RFOUNDRY_MARK[0] && RFOUNDRY_MARK.every((b, k) => app[i + k] === b)) return true;
		return false;
	}

	// ---- the cable pulled out and put back
	unplug() {
		const s = this.stream;
		s.lost = true;
		s.closed = true;
		s.write = async () => { throw new DOMException("The device has been lost.", "NetworkError"); };
		this.unplugged = true;
		this.events.push("unplugged");
	}

	plug() {
		if (!this.unplugged) return;
		this.unplugged = false;
		this.stream = this.makeStream();
		this.events.push("plugged in");
	}

	// A word of the RAM copy of the version string (the build's ram address), else 0
	versionWord(a) {
		const build = this.build || buildNamed(this.usmart);
		if (!build?.ram) return 0;
		const text = new TextEncoder().encode(`${runtimeVersion(build, this.variant)}\0`);
		const o = a - build.ram;
		if (o < 0 || o >= text.length) return 0;
		const w = new Uint8Array(4);
		w.set(text.subarray(o, o + 4));
		return u32le(w, 0);
	}

	stub() {
		const ib = this.inb;
		if (ib.length < 6) return 0;
		if (ib[0] !== 0x02) {
			this.inb = ib.slice(1);
			return 1;
		}
		const op = ib[1], ln = (ib[2] << 8) | ib[3];
		if (ib.length < 6 + ln) return 0;
		const p = ib.slice(6, 6 + ln);
		this.inb = ib.slice(6 + ln);
		if (sum8(p) !== ib[4]) return this.reply(BADSUM, new Uint8Array(0)), 1;
		if (op === 0x03 && this.faults.resetDamage > 0 && u32be(p, 0) === SYS_SOFT_RSTN) {
			this.faults.resetDamage--;
			if (this.faults.resetSilent) return 1;
			return this.reply(this.faults.resetStatus || BADSUM, new Uint8Array(0)), 1;
		}
		if (op === 0x0E && p[4] === 0x80 && this.faults.probeDamage > 0) {
			this.faults.probeDamage--;
			return this.reply(BADSUM, new Uint8Array(0)), 1;
		}
		// the memory a request selects: the NAND only through the stub's NAND path (flags bit 2, the stub configured for
		// a NAND board), the data flash only on a radio that has one
		const mem = (base, flags, cs) => {
			if (!(flags & 1) || (base !== SSI_PROG && !((flags & 2) && cs === 18))) return null;
			if (base === SSI_PROG) return this.progmem;
			if (flags & 4) return this.nand && this.stubCfg.flags & 1 ? this.nand : null;
			return this.nand ? null : this.q128;
		};
		const blank = (sec) => sec === BLANK_SECTOR || sec.every((b) => b === 0xFF);
		// a NAND page (2 KB) or sector (4 KB) at a whose ECC fails (faults.nandEcc)
		const eccBad = (m, a, n) => m === this.nand && this.faults.nandEcc.some((x) => x >= a && x < a + n);
		const crcOf = (sec) => (sec === BLANK_SECTOR ? BLANK_CRC : crc32(sec));
		const univ = this.loaded.length >= 0xC0 && String.fromCharCode(...this.loaded.subarray(0x80, 0x84)) === "UCFG";
		const be = (v) => new Uint8Array([v >>> 24, (v >>> 16) & 0xFF, (v >>> 8) & 0xFF, v & 0xFF]);
		if (op === 0x01 && this.faults.lostHellos.shift()) return 1;
		if (op === 0x01 && univ) {		// the universal stub: protocol 6 or 7, board and flags echoed, its RAM footprint
			const run = u32le(this.loaded, 0xB8), end = u32le(this.loaded, 0xBC);
			this.reply(OK, concat(new TextEncoder().encode("C7STUB"), new Uint8Array([this.stubPass ? 8 : this.stubWrite ? 7 : 6, 0x04, 0x08]), be(0x10000), be(0x0808),
				new Uint8Array([this.stubCfg.board, this.stubCfg.flags]), be(run), be(this.loaded.length), be(end - 0x1004),
				be(end - 0x1000), be(end), be(200)));
		} else if (op === 0x0E && univ && this.stubWrite) {	// WRITE: erase, program, read back one sector
			const m = mem(u32be(p, 0), p[4], p[5]), a = u32be(p, 6);
			if ((p.length !== 10 && p.length !== 10 + SECTOR) || a % SECTOR || p[4] & ~3) return this.reply(0x0B, new Uint8Array(0)), 1;
			if (!m || this.nand && m === this.nand) return this.reply(0x0F, new Uint8Array(0)), 1;
			if (m === this.progmem && a < 0xC000 && !(a === 0 && this.romEntry !== null)) throw new Error("simulated radio: a write reached the bootloader");
			if (this.faults.writeStatus) return this.reply(this.faults.writeStatus, new Uint8Array(0)), 1;
			if (p.length > 10) m.set(p.subarray(10), a);
			else m.fill(0xFF, a, a + SECTOR);
			if (p.length > 10 && this.faults.badWrite > 0) {	// a data write reads back wrong
				this.faults.badWrite--;
				m[a + 100] ^= 0x10;
			}
			this.writes++;
			this.reply(OK, be32(crc32(m.subarray(a, a + SECTOR))));
		} else if (op === 0x0D && univ) {
			if (p.length !== 16) return this.reply(0x0B, new Uint8Array(0)), 1;
			this.configs.push(p);
			this.stubCfg = { board: p[12], flags: p[13] };
			if (p[14] === 3 && !u32le(this.loaded, UCFG_UART)) this.loaded.set(le32(CABLE_UARTS[this.rx2 ? 1 : 0]), UCFG_UART);	// the UART it came in on
			this.ledPins.add(p[10]).add(p[11]);
			this.reply(OK, new Uint8Array(0));
		} else if (op === 0x01) this.reply(OK, concat(new TextEncoder().encode("C7STUB"), new Uint8Array([1, 0x04, 0x08]), le32(0x10000)));
		else if (op === 0x02) {
			const a = u32be(p, 0), n = (p[4] << 8) | p[5];
			const now = (-Math.floor(performance.now() * this.clock / 1000)) >>> 0;
			const run = univ ? u32le(this.loaded, 0xB8) : 0;
			if (univ && a >= run && a + n <= run + this.loaded.length) return this.reply(OK, this.loaded.slice(a - run, a - run + n)), 1;	// the stub's own image
			this.reply(OK, a === TIMER2_VALUE ? le32(now) : n === 4 && this.ram.has(a) ? le32(this.ram.get(a)) : new Uint8Array(n));
		} else if (op === 0x03) {
			if (u32be(p, 0) === WDT_EN && u32le(p, 4) === 0) this.events.push("wdt-off");
			if (u32be(p, 0) === CRASH_SOFT_MARK && u32le(p, 4) === CRASH_BOOT_SOFT) this.events.push("soft-mark");
			if (u32be(p, 0) === SYS_SOFT_RSTN && this.passUp) {	// the second SoC restarts; the first still passes
				this.events.push("reset (second SoC)");
				this.state = "passed";
				this.inb = new Uint8Array(0);
				return 1;
			}
			if (u32be(p, 0) === SYS_SOFT_RSTN) {
				this.events.push("reset");
				this.led = "off";
				this.softReset = true;
				this.boot();
				return 1;
			}
			if (p.length === 8) this.ram.set(u32be(p, 0), u32le(p, 4));
			this.reply(OK, new Uint8Array(0));
		} else if (op === OP_PASS && univ && this.stubPass && this.rx2 && !this.passUp) {
			if (p.length !== 12) return this.reply(0x0B, new Uint8Array(0)), 1;
			if (this.faults.passStatus.length) {
				const st = this.faults.passStatus.shift();
				if (st !== null) this.reply(st, new Uint8Array(0));
				return 1;
			}
			this.reply(OK, new Uint8Array(0));
			this.passUp = true;
			this.passSaved = [this.loaded, this.stubCfg];
			this.swapSecond(true);
			this.events.push("pass");
			this.state = "passed";
			if (this.secondIn) [this.state, this.loaded, this.stubCfg] = this.secondIn;
			const greet = () => {	// the BL2 greets again and again
				if (!this.passUp || this.state !== "rom") return;
				this.send(new Uint8Array([0x02, 0x24, 0x00, 0x03]));
				setTimeout(greet, 300);
			};
			greet();
		} else if (op === 0x05) {
			const m = mem(u32be(p, 0), p[4], p[5]);
			const txn = (p[6] << 8) | p[7], rxn = (p[8] << 8) | p[9], tx = p.subarray(10, 10 + txn);
			let body = new Uint8Array(rxn);
			const nandBus = this.nand && u32be(p, 0) !== SSI_PROG && (p[4] & 2) && p[5] === 18;
			if (nandBus && tx[0] === 0x9F && txn === 2) body = new Uint8Array([0x98, 0xE2]).subarray(0, rxn);
			else if (nandBus && tx[0] === 0x13) this.nandPage = (tx[1] << 16) | (tx[2] << 8) | tx[3];	// page read
			else if (nandBus && tx[0] === 0x0F && tx[1] === 0xC0) body[0] = eccBad(this.nand, this.nandPage * 2048, 2048) ? 0x20 : 0;
			else if (nandBus && tx[0] === 0x03) {	// read from the cache: the page last read
				const at = this.nandPage * 2048 + ((tx[1] << 8) | tx[2]);
				body = this.nand.subarray(at, at + rxn).slice();
			} else if (!m) body.fill(0xFF);
			else if (tx[0] === 0x9F) body = new Uint8Array([0xC8, 0x40, m === this.progmem ? 0x14 : 0x18]).subarray(0, rxn);
			else if (tx[0] === 0x03) body = m.slice((tx[1] << 16) | (tx[2] << 8) | tx[3]).subarray(0, rxn);
			else if (tx[0] === 0x06) this.wel = true;
			else if (tx[0] === 0x05) body[0] = this.wel ? 2 : 0;
			else if (tx[0] === 0x20 || tx[0] === 0x02) {
				const a = (tx[1] << 16) | (tx[2] << 8) | tx[3];
				if (this.wel && m === this.progmem && a < 0xC000 && !(a < SECTOR && this.romEntry !== null)) throw new Error("simulated radio: a write reached the bootloader");
				if (this.wel) {
					if (tx[0] === 0x20) m.fill(0xFF, a, a + SECTOR);
					else for (let i = 4; i < tx.length; i++) m[a + i - 4] &= tx[i];
					this.writes++;
				}
				this.wel = false;
			}
			this.reply(OK, body);
		} else if (op === 0x07) {
			const m = mem(u32be(p, 0), p[4], p[5]);
			const a = u32be(p, 6), n = (p[10] << 8) | p[11];
			if (eccBad(m, a, n * SECTOR)) return this.reply(0x0D, new Uint8Array(0)), 1;
			const out = [];
			for (let i = 0; i < n; i++) {
				let at = a + i * SECTOR;
				const k = this.faults.misplace.indexOf(at);
				if (k >= 0) {
					this.faults.misplace.splice(k, 1);
					at += SECTOR;
				}
				const sec = m ? m.subarray(at, at + SECTOR) : BLANK_SECTOR;
				out.push(be32(crcOf(sec)), new Uint8Array([blank(sec) ? 1 : 0]));
			}
			this.reply(OK, concat(...out));
		} else if (op === 0x08 || op === 0x0A) {
			if (op === 0x08) this.ledPins.add(p[0]).add(p[1]);
			if (op === 0x0A) this.led = p[1] ? "sequence" : "slow";
			this.reply(OK, new Uint8Array(0));
		} else if (op === 0x09) {
			const m = mem(u32be(p, 0), p[4], p[5]);
			const a = u32be(p, 6), n = p[10], packed = p[11];
			this.led = "fast";
			for (let i = 0; i < n; i++) {
				let at = a + i * SECTOR;
				const k = this.faults.misplace.indexOf(at);
				if (k >= 0) {
					this.faults.misplace.splice(k, 1);
					at += SECTOR;
				}
				if (eccBad(m, at, SECTOR)) return this.reply(0x0D, new Uint8Array(0)), 1;	// and nothing after it
				const sec = m ? m.subarray(at, at + SECTOR) : BLANK_SECTOR;
				const crc = be32(crcOf(sec));
				let rec;
				if (blank(sec)) rec = concat(crc, new Uint8Array([2, 0, 0]));
				else {
					const z = packed ? encodeBlock(sec) : sec;
					const use = packed && z.length < SECTOR - 16 ? z : sec;
					rec = concat(crc, new Uint8Array([use === z && packed ? 1 : 0, use.length >> 8, use.length & 0xFF]), use);
				}
				this.reply(OK, rec);
			}
		} else this.reply(BADOP, new Uint8Array(0));
		return 1;
	}

	reply(status, body) {
		const f = concat(new Uint8Array([0x02, status, body.length >> 8, body.length & 0xFF, sum8(body), 0x03]), body);
		if (this.faults.flip && body.length > 8 && this.rand() / 255 < this.faults.flip) f[6 + (body.length >> 1)] ^= 0x10;
		this.send(f);
	}
}

// Power the simulated radio on after `ms` (what the user does when the page asks)
export const later = (ms, fn) => sleep(ms).then(fn);
