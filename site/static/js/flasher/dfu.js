// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AnyRoad (TYT / Baofeng STM32) DFU bootloader over WebUSB. Protocol: docs/spec/hardware-dm1701.md 15.1-15.3, as
// tools/rfoundry/rfoundry/dfu.py drives it: only the plan's sectors are erased and written, each 1024-byte block
// XORed with the model key (every sector starts a multiple of 1024 bytes after the application base, so each block
// starts at key index 0). The bootloader can't read flash back (the radios are at read protection level 1).

import { BLOCK, FIRST_BLOCK } from "./plan.js";
import * as protect from "./protect.js";
import { hex, le32, sha256, sleep } from "./bytes.js";

export const KEY_LEN = 1024;
export const EXIT_ADDR = 0x08000000;
const DNLOAD = 1, GETSTATUS = 3, CLRSTATUS = 4, ABORT = 6;
const ST_IDLE = 2, ST_DNBUSY = 4, ST_DNIDLE = 5, ST_ERROR = 10;
const STATE_NAMES = ["appIDLE", "appDETACH", "dfuIDLE", "dfuDNLOAD-SYNC", "dfuDNBUSY", "dfuDNLOAD-IDLE",
	"dfuMANIFEST-SYNC", "dfuMANIFEST", "dfuMANIFEST-WAIT-RESET", "dfuUPLOAD-IDLE", "dfuERROR"];

export class DfuError extends Error {}

export async function checkKey(key, board) {
	if (key.length !== KEY_LEN) throw new DfuError(`the key is ${key.length} bytes, expected ${KEY_LEN}`);
	if (await sha256(key) !== board.key_sha256) throw new DfuError(`this is not the ${board.name} bootloader key`);
	return key;
}

export function xorBlock(block, key) {
	const out = new Uint8Array(block.length);
	for (let i = 0; i < block.length; i++) out[i] = block[i] ^ key[i];
	return out;
}

// A transport has: out(request, value, data?) and in(request, length, value = 0) -> Uint8Array, both class requests on
// the DFU interface. WebUsbTransport is the real one; fake.js has a simulated bootloader.
export class Dfu {
	constructor(transport, { log = () => {}, wait = sleep } = {}) {
		this.t = transport;
		this.log = log;
		this.wait = wait;
	}

	async getStatus() {
		const r = await this.t.in(GETSTATUS, 6);
		if (r.length !== 6) throw new DfuError(`short GETSTATUS reply (${r.length} bytes)`);
		return { status: r[0], pollMs: r[1] | (r[2] << 8) | (r[3] << 16), state: r[4] };
	}

	async waitIdle() {
		let st;
		for (let attempt = 0; attempt < 20; attempt++) {
			st = await this.getStatus();
			if (st.state === ST_IDLE) return;
			await this.t.out(attempt < 10 ? CLRSTATUS : ABORT, 0);
		}
		throw new DfuError(`the bootloader stays in state ${STATE_NAMES[st.state] || st.state}, not dfuIDLE: power-cycle the radio into the bootloader and try again`);
	}

	async waitDone(what) {
		for (let i = 0; i < 4000; i++) {
			const st = await this.getStatus();
			if (st.state === ST_ERROR || st.status !== 0) throw new DfuError(`${what} failed: status ${st.status}, state ${STATE_NAMES[st.state] || st.state}`);
			if (st.state === ST_DNIDLE) return;
			if (st.state !== ST_DNBUSY) throw new DfuError(`${what}: unexpected state ${STATE_NAMES[st.state] || st.state}`);
			await this.wait(Math.max(st.pollMs, 1));
		}
		throw new DfuError(`${what}: the bootloader stayed busy`);
	}

	async vendor(b0, b1) {
		await this.t.out(DNLOAD, 0, new Uint8Array([b0, b1]));
		await this.getStatus();
		await this.wait(100);
		await this.getStatus();
		await this.waitIdle();
	}

	async command(cmd, addr, what) {
		const data = new Uint8Array(5);
		data[0] = cmd;
		data.set(le32(addr), 1);
		await this.t.out(DNLOAD, 0, data);
		await this.waitDone(what);
	}

	// Erase the plan's sectors (in the bootloader's order), write each, exit (the radio restarts). A codec move erases the
	// application's first sector first and writes it last (plan.js writeOrder): a move cut short leaves no application
	// to start. programMode: this
	// bootloader session already took 91 01 (a backup read its SPI flash, origbackup.js); the bootloader takes 91 01 only
	// once, so the write starts at 91 31
	async run(plan, key, progress = () => {}, { programMode = false } = {}) {
		const base = plan.board.app_base;
		// checked before the erase: every block is XORed with it, so a missing key would stop at the first block with
		// the application area already erased
		if (!key || key.length !== KEY_LEN) throw new DfuError(`no bootloader key for ${plan.board.name || "this radio"}`);
		// makePlan refuses or carves these; a plan built another way is checked again before anything is sent
		for (const s of plan.erase) protect.check(plan.board.protect, "progmem", s.addr - plan.board.rom_base, s.addr + s.size - plan.board.rom_base, "erase");
		for (const st of plan.writes) if ((st.sector.addr - base) % KEY_LEN) throw new DfuError(`sector ${hex(st.sector.addr)} is not key-aligned`);
		await this.waitIdle();
		if (!programMode) await this.vendor(0x91, 0x01);
		await this.vendor(0x91, 0x31);
		for (const s of plan.eraseOrder) {
			this.log(`erase sector ${s.index} at ${hex(s.addr)}`);
			await this.command(0x41, s.addr, `erase ${hex(s.addr)}`);
		}
		const total = plan.totalBlocks;
		let done = 0;
		for (const st of plan.writeOrder) {
			const addr = st.sector.addr;
			this.log(`write sector ${st.sector.index}: ${st.blocks.length} blocks`);
			await this.command(0x21, addr, `set address ${hex(addr)}`);
			for (const [num, blk] of st.blocks) {
				if (blk.length !== BLOCK) throw new DfuError(`block of ${blk.length} bytes`);
				await this.t.out(DNLOAD, num, xorBlock(blk, key));
				await this.waitDone(`block ${num} at ${hex(addr + (num - FIRST_BLOCK) * BLOCK)}`);
				progress(++done, total);
			}
		}
		await this.command(0x21, EXIT_ADDR, `set address ${hex(EXIT_ADDR)}`);
		await this.t.out(DNLOAD, 0);
		try { await this.getStatus(); } catch (e) { /* the radio restarts; it may not answer */ }
	}
}

// ---------------------------------------------------------------------------------------------------------------
// WebUSB

// The radio's own firmware, switched on normally, is a DFU device with the bootloader's IDs and strings, but erasing
// or writing through it can reach the bootloader's sectors (hardware-dm1701.md 15.1). names: the DFU interface strings,
// alt 0 first. A board with a declared bootloader layout (dfu_layout) accepts only that; any other refuses a layout
// that shows only the bootloader's sectors (from 0x08000000, at most BOOT_AREA bytes), as every original firmware's
// does. A bootloader shows the application area, so one that listed the whole flash would still pass. The same rule
// as rfoundry's dfu.normal_mode.
const BOOT_AREA = 0xC000;
const UNIT = { K: 1024, M: 1024 * 1024 };
// The first region of a DfuSe interface string ("@name /0xADDR/NN*SSSKg,..."): [start, bytes], null if it has none
export function dfuRegion(name) {
	const m = /\/0x([0-9a-f]+)\/([^/]*)/i.exec(name || "");
	if (!m) return null;
	let bytes = 0;
	for (const [, n, size, unit] of m[2].matchAll(/(\d+)\*(\d+)\s*([KM]?)/g)) bytes += Number(n) * Number(size) * (UNIT[unit] || 1);
	return [parseInt(m[1], 16), bytes];
}

export function normalMode(names, board) {
	const norm = (n) => (n || "").split(/\s+/).filter(Boolean).join(" ");
	// the layout is the first alternate's: one that couldn't be read says nothing, whatever the others are
	if (board?.dfu_layout) return !!norm(names[0]) && norm(names[0]) !== norm(board.dfu_layout);
	return names.filter(Boolean).map(norm).some((n) => {
		const r = dfuRegion(n);
		return !!r && r[0] === 0x08000000 && r[1] <= BOOT_AREA;
	});
}

export class NormalModeError extends DfuError {
	constructor(layout) {
		super(`the radio is switched on normally, not in its bootloader (layout ${layout})`);
		this.name = "NormalModeError";
		this.layout = layout;
	}
}

export const usbSupported = () => typeof navigator !== "undefined" && "usb" in navigator;

// A WebUSB call the radio never answers waits forever, and the page with it (#446). rfoundry gives each control transfer
// 5 s (dfu.py), a sector erase included; twice that with no reply is a lost connection. errorText reads the "USB
// transfer" prefix as one
export const USB_TIMEOUT_MS = 10000;
const NAME_TIMEOUT_MS = 2000;	// an interface name: a device answers in milliseconds, and the install goes on without it
class NoReplyError extends DfuError {}
function timed(promise, what, ms) {
	let timer;
	const late = new Promise((_, reject) => {
		timer = setTimeout(() => reject(new NoReplyError(`USB transfer timeout: no reply to ${what} in ${ms / 1000} s`)), ms);
	});
	return Promise.race([promise, late]).finally(() => clearTimeout(timer));
}

// A standard descriptor's bytes
async function descriptor(device, what, value, index, length, timeoutMs) {
	const r = await timed(device.controlTransferIn({ requestType: "standard", recipient: "device", request: 6, value, index }, length),
		`${what} descriptor`, timeoutMs);
	if (r.status !== "ok") throw new DfuError(`USB transfer ${r.status}`);
	return new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
}

// A string descriptor's text (US English)
async function readString(device, index, timeoutMs) {
	const b = await descriptor(device, "string", 0x0300 | index, 0x0409, 255, timeoutMs);
	return new TextDecoder("utf-16le").decode(b.subarray(2, Math.min(b[0], b.length)));
}

// Every alternate setting with its interface string (name, null when it can't be read), in configuration order.
// Browsers leave interfaceName empty (no install ever had one), so a missing string is read through the configuration
// descriptor's iInterface. had: an earlier call's result, whose names are kept. Never throws; the first request with no
// reply ends the reading
async function interfaceNames(device, timeoutMs, had = null) {
	const alts = had || device.configuration.interfaces.flatMap((i) => i.alternates.map((a) =>
		({ num: i.interfaceNumber, alt: a.alternateSetting ?? 0, a, name: a.interfaceName || null })));
	if (alts.every((x) => x.name)) return alts;
	const ms = Math.min(timeoutMs, NAME_TIMEOUT_MS);
	const strings = new Map();
	try {
		const head = await descriptor(device, "configuration", 0x0200, 0, 9, ms);
		const d = head.length >= 4 ? await descriptor(device, "configuration", 0x0200, 0, head[2] | (head[3] << 8), ms) : head;
		for (let o = 0; o + 1 < d.length && d[o] >= 2; o += d[o])
			if (d[o + 1] === 4 && d[o] >= 9 && o + 9 <= d.length && d[o + 8]) strings.set(`${d[o + 2]}/${d[o + 3]}`, d[o + 8]);
	} catch (e) {
		return alts;
	}
	for (const x of alts) {
		const index = strings.get(`${x.num}/${x.alt}`);
		if (x.name || !index) continue;
		try {
			x.name = await readString(device, index, ms) || null;
		} catch (e) {
			if (e instanceof NoReplyError) break;
		}
	}
	return alts;
}

export class WebUsbTransport {
	constructor(device, intf, timeoutMs = USB_TIMEOUT_MS, names = []) {
		this.device = device;
		this.intf = intf;
		this.timeoutMs = timeoutMs;
		this.names = names;
	}

	// original: the caller only reads (version read, backup), so the radio switched on normally
	// is not refused; it tells the two apart from fingerprint()
	static async request(board, { original = false } = {}) {
		const [vendorId, productId] = board.dfu_ids;
		const device = await navigator.usb.requestDevice({ filters: [{ vendorId, productId }] });
		return WebUsbTransport.open(device, original ? null : board);
	}

	// board: refuse the radio switched on normally before any DFU request. The strings are read before the claim; one
	// still missing is read again after it, since a host may refuse control transfers to an unclaimed device
	// timeoutMs: how long any one USB call may go unanswered
	static async open(device, board = null, { timeoutMs = USB_TIMEOUT_MS } = {}) {
		await timed(device.open(), "open", timeoutMs);
		try {
			return await WebUsbTransport.claim(device, board, timeoutMs);
		} catch (e) {
			try { await device.close(); } catch (e2) { /* gone */ }
			throw e;
		}
	}

	static async claim(device, board, timeoutMs) {
		if (device.configuration === null) await timed(device.selectConfiguration(1), "select configuration", timeoutMs);
		const all = await interfaceNames(device, timeoutMs);
		const dfu = all.filter((x) => x.a.interfaceClass === 0xFE && x.a.interfaceSubclass === 0x01);
		const refuse = () => {
			const names = dfu.map((x) => x.name);
			if (board && normalMode(names, board)) throw new NormalModeError(names[0]);
		};
		refuse();
		if (!dfu.length) throw new DfuError("the device has no DFU interface");
		const intf = dfu[0].num;
		try {
			await timed(device.claimInterface(intf), "claim interface", timeoutMs);
		} catch (e) {
			if (e instanceof DfuError) throw e;
			throw new DfuError(`cannot open the bootloader (${e.message}). Close other programs that use the radio.`);
		}
		if (dfu.some((x) => !x.name)) {
			await interfaceNames(device, timeoutMs, all);
			refuse();
		}
		return new WebUsbTransport(device, intf, timeoutMs, all.map((x) => x.name));
	}

	async out(request, value, data) {
		const r = await timed(this.device.controlTransferOut({ requestType: "class", recipient: "interface", request, value, index: this.intf },
			data || new Uint8Array(0)), `request ${request}`, this.timeoutMs);
		if (r.status !== "ok") throw new DfuError(`USB transfer ${r.status}`);
		return r.bytesWritten;
	}

	async in(request, length, value = 0) {
		const r = await timed(this.device.controlTransferIn({ requestType: "class", recipient: "interface", request, value, index: this.intf }, length),
			`request ${request}`, this.timeoutMs);
		if (r.status !== "ok") throw new DfuError(`USB transfer ${r.status}`);
		return new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
	}

	async stringDescriptor(index) {
		try {
			return await readString(this.device, index, this.timeoutMs);
		} catch (e) {
			return null;	// the device gives none
		}
	}

	// What the bootloader shows: the strings the model fingerprint table will be built from (interfaces: null for one
	// that couldn't be read)
	async fingerprint() {
		const d = this.device;
		const names = this.names;
		return { string1: await this.stringDescriptor(1), manufacturer: d.manufacturerName, product: d.productName,
			serial: d.serialNumber, version: `${d.deviceVersionMajor}.${d.deviceVersionMinor}.${d.deviceVersionSubminor}`, interfaces: names };
	}

	async close() {
		try { await this.device.close(); } catch (e) { /* already gone: the radio restarted */ }
	}
}
