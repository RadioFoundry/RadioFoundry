// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Talking to a radio that runs RadioFoundry, over its USB serial port (WebSerial): the debug link (docs/spec/debuglink.md:
// VERSION, INFO_CHIP, READ_MEM) and the open-firmware CPS reads (docs/spec/open-firmware-cps.md 2.1 and 3: area 1 the
// SPI flash, 5 the MCU flash, 9 the radio info, 10 the flash security registers). Read only, apart from the CPS
// codeplug writes restore uses (X 1-3), which the radio limits to the codeplug areas, and HWOPT SET for a hardware
// option an install learned (origversion.js).

import { be32, concat, le32, sleep, u16be, u16le, u32le, toHex } from "./bytes.js";
import { wire, note, setCrash } from "../diag.js";
import { VIEW_CRASH, crashLines } from "./crash.js";
import { serialApi, usbSerialNeeded, UsbSerialPort } from "./usbserial.js";
import { usbSerialChip, isRadioUsb, CABLE_FILTERS, SHORT_REPLY } from "./adapter.js";

export { serialApi };

export const RFOUNDRY_USB = { usbVendorId: 0x1FC9, usbProductId: 0x0094 };
// USB-serial chips found in programming cables (adapter.js CHIPS + AIOC; tools/serial_loader.py USB_SERIAL has them by
// product id too), for the port chooser on radios that talk over their programming cable
export const CABLES = CABLE_FILTERS;
// The same radio as a USB network adapter (CDC-NCM, docs/spec/usb-network.md 1): no serial port, and the OS network
// driver owns the interfaces, so a page can only see that it is there (WebUSB lists it without claiming it) and ask
// it for the serial port (netmode.js)
export const RFOUNDRY_NET = { vendorId: 0x1FC9, productId: 0x0096 };
const SOF1 = 0xA5, SOF2 = 0x5A;
export const CMD = { PING: 0x01, VERSION: 0x02, GET_VIEW: 0x09, INFO_CHIP: 0x0B, READ_MEM: 0x0C, REBOOT: 0x0D, STORAGE: 0x0F, HWOPT: 0x21, SUPPORT: 0x25, SATELLITE: 0x26 };
const VERSION_BUILD = 1;	// VERSION's request byte: start=, preset= and off= alone (debuglink.md 3.1)
// The status a command not built in, or with nothing to act on, answers (debuglink.md 2)
const DL_UNAVAILABLE = 4;

export class LinkError extends Error {}

// A fault of the programming cable itself (its USB-serial adapter, its driver, its wiring), told from a radio that
// doesn't answer, so the page can say what to do about the cable. code: "stalled" (the adapter or its driver stopped
// taking data, or never opened), "noise" (data keeps coming that nothing asked for), "dropped" (the cable left the
// computer's USB)
export class CableError extends Error {
	constructor(code, message) {
		super(message);
		this.name = "CableError";
		this.code = code;
	}
}

// The browser's chooser closed with no device picked (Cancel): nothing was tried, so nothing failed
export const noDeviceChosen = (e) => browserErrorKey(e) === "flash.err.no_device";

// The flash.err.* text for one of the browser's own USB or serial errors (a DOMException, by name), or null. The
// browser's words ("Failed to open serial port.") say little; every tool shows what to do, with them after it
export function browserErrorKey(e) {
	const raw = e?.message || String(e);
	switch (e?.name) {
	case "NotFoundError": return /disconnect/i.test(raw) ? "flash.err.disconnected" : "flash.err.no_device";
	// "Access denied" on opening a USB device is the device's driver or another program (Windows without WinUSB), not the page
	// "Must be handling a user gesture": the port chooser opens only on a click, and the click was spent on an earlier wait
	// (a lost port closing, a slow check): clicking again works
	case "SecurityError": return /access denied/i.test(raw) ? "flash.err.usb_busy" : /user gesture/i.test(raw) ? "flash.err.gesture" : "flash.err.security";
	case "InvalidStateError": return "flash.err.port_open";
	case "NotAllowedError": return "flash.err.not_allowed";
	case "NetworkError": return /open serial port/i.test(raw) ? "flash.err.port_busy" : /claim|access denied/i.test(raw) ? "flash.err.usb_busy" : "flash.err.connection_lost";
	case "BufferOverrunError": case "BreakError": case "FramingError": case "ParityError": return "flash.err.connection_lost";
	// usbserial.js on a USB-serial chip it has no driver for (CH340, CP210x, PL2303)
	case "NotSupportedError": return /serial device this page/i.test(raw) ? "flash.err.usb_chip" : null;
	default: return null;
	}
}

// No connection to a radio, for a reason on the user's side: no port, driver or permission, the wrong port, a radio that
// is off or runs something else, a cable that fails or was pulled out, a browser without the API. Not the port this page
// left open itself (InvalidStateError), which is a fault of the page
const CONNECT_KEYS = new Set(["no_device", "disconnected", "usb_busy", "port_busy", "gesture", "not_allowed", "connection_lost", "usb_chip", "no_answer",
	"not_rfoundry", "openfw", "rfoundry_nodebug", "no_serial", "no_usb", "normal_mode", "not_in_bootloader"].map((k) => `flash.err.${k}`).concat("flash.origbackup.unknown_device"));
const CONNECT_CODES = new Set(["no_serial", "no_answer", "no_answer_cable", "not_rfoundry", "openfw"]);	// transport.js TransportError
export function connectFailure(e) {
	if (e instanceof CableError) return true;
	if (e?.name === "TransportError") return CONNECT_CODES.has(e.code);
	return CONNECT_KEYS.has(typeof e?.key === "string" ? e.key : browserErrorKey(e));
}

// Web Serial, or WebUSB standing in for it where Web Serial reaches no USB device (usbserial.js)
export const serialSupported = () => typeof navigator !== "undefined" && ("serial" in navigator || usbSerialNeeded());

// CRC-16/CCITT-FALSE
export function crc16(data, crc = 0xFFFF) {
	for (const b of data) {
		crc ^= b << 8;
		for (let i = 0; i < 8; i++) crc = crc & 0x8000 ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF;
	}
	return crc;
}

export function frame(cmd, seq, payload = new Uint8Array(0)) {
	const body = concat(new Uint8Array([cmd, seq, payload.length & 0xFF, payload.length >> 8]), payload);
	const c = crc16(body);
	return concat(new Uint8Array([SOF1, SOF2]), body, new Uint8Array([c & 0xFF, c >> 8]));
}

// [{cmd, seq, payload, end}] for each complete, CRC-valid frame in buf
export function parseFrames(buf) {
	const out = [];
	let i = 0;
	while (i + 8 <= buf.length) {
		if (buf[i] !== SOF1 || buf[i + 1] !== SOF2) { i++; continue; }
		const n = u16le(buf, i + 4);
		const e = i + 8 + n;
		if (e > buf.length) break;
		const body = buf.subarray(i + 2, i + 6 + n);
		if (u16le(buf, i + 6 + n) === crc16(body)) {
			out.push({ cmd: buf[i + 2], seq: buf[i + 3], payload: buf.slice(i + 6, i + 6 + n), end: e });
			i = e;
		} else i++;
	}
	return out;
}

export function parseKv(text) {
	const out = {};
	for (const line of text.split("\n")) {
		const k = line.indexOf("=");
		if (k > 0) out[line.slice(0, k).trim()] = line.slice(k + 1).trim();
	}
	return out;
}

// A byte stream with a receive buffer: WebSerial in the browser, fake.js in tests and the simulator.
// Web Serial's non-fatal read errors: the reader ends, port.readable is a new stream. They never end the reading: a
// programming cable on a radio that is switched off sees a break after break for as long as it stays off (hundreds
// while the user power-cycles it for the boot ROM), and a cap on them once stopped the reading for good with the radio
// still there, so every later reply went unread. From GLITCH_BURST errors in a row without data, the loop waits
// GLITCH_PAUSE ms before the next reader, so a line that keeps erroring can't spin it, and only every GLITCH_NOTE-th
// error goes to the log.
const SOFT_READ_ERRORS = new Set(["FramingError", "ParityError", "BreakError", "BufferOverrunError"]);
const GLITCH_BURST = 20, GLITCH_PAUSE = 20, GLITCH_NOTE = 100;
// How long the port may take to open, and to take a write (plus the write's time on the line), in ms. A healthy
// adapter does both at once; one whose driver hangs never does, and the page would wait on it forever. A tab the
// browser froze meanwhile gets LATE_GRACE more, so its timer can't win against a write that did finish.
// others: the ports still unchecked once a radio answered, all of them together (knownRadioPort)
export const limits = { open: 10000, write: 5000, sendCheck: 1500, others: 1500 };
// The send check a programming cable gets as it opens (sendsData): this many bytes of 0xFF, through a port opened with a
// buffer of SEND_CHECK_CHUNK, must leave within their time on the line plus limits.sendCheck. An adapter whose sending
// side hung takes about 1-3 KB into the system's queue and then nothing more, while its receiving side still works, so
// the radio's greeting arrives and none of the answers leave. The page opens its port with a 64 KB buffer, where every
// write the page makes is taken at once, so only a write larger than all the queues together shows it. 0xFF holds the
// line low for its start bit only: the least a radio that senses PTT on that line can see
const SEND_CHECK_BYTES = 8192, SEND_CHECK_CHUNK = 256;
// A port is closed only once what was written to it has had its time on the line, plus OUT_SETTLE ms for the adapter's
// own FIFO, and never later than OUT_WAIT_MAX ms. A Prolific adapter on macOS whose port was closed with data still
// going out took no data at all from then on, through every later open, until it was unplugged (that is how a cable
// "got stuck" after the boot ROM wait, which keeps answers going out). No drain call does this: see sendsData
const OUT_SETTLE = 150, OUT_WAIT_MAX = 3000;
const PACE_CHUNK = 128;	// bytes per paced write: a burst at the cable's own rate stays in the radio's FIFOs
// ms the bytes take on the line at baudRate (8N1: 10 bits a byte)
const lineMs = (bytes, baudRate) => Math.ceil((bytes * 10 * 1000) / (baudRate || 115200));
const LATE_GRACE = 500;
const LATE = Symbol("late");
// p's result, or LATE when it takes longer than ms; p is never left as an unhandled rejection
async function within(p, ms) {
	let timer;
	p.catch(() => {});
	const late = new Promise((r) => { timer = setTimeout(() => r(LATE), ms); });
	try {
		const first = await Promise.race([p, late]);
		return first !== LATE ? first : await Promise.race([p, sleep(LATE_GRACE).then(() => LATE)]);
	} finally {
		clearTimeout(timer);
	}
}

// Resolves when the stream (SerialStream, or a test's without arrived) gets bytes, or after a moment
export const moreData = (s) => (s.arrived ? Promise.race([s.arrived(20), sleep(20)]) : sleep(1));

const closing = new Map();	// port -> the close under way (SerialStream.close): an open waits for it

export class SerialStream {
	constructor(port) {
		this.port = port;
		this.buf = new Uint8Array(0);
		this.closed = false;
		this.lost = false;	// the pump ended without close(): the device is gone
		this.fault = null;	// a CableError that ended the writing: every later write fails with it at once
		this.passHome = null;	// the rate to go back to when a stub's pass-through ends (stub.js passRate)
		this.pace = 0;	// bit/s the writes stay under while a stub passes the cable through (stub.js passRate); 0: none
		this.lineErrors = 0;	// framing, parity and overrun errors and breaks since the port opened
		// what came in since the port opened, for a report when nothing answered as expected (silence())
		this.received = 0;
		this.first = new Uint8Array(0);
		this.outUntil = 0;	// Date.now() by which everything written so far has left (close waits for it)
	}

	static async request() {
		const port = await serialApi().requestPort({ filters: [RFOUNDRY_USB] });
		return SerialStream.open(port);
	}

	// Any serial port (USB-serial programming cables on radios without USB)
	static async requestAny() {
		return SerialStream.open(await serialApi().requestPort());
	}

	// Chrome's default 255 byte buffer stops the USB reads whenever the page is busy for a moment; the radio gives up
	// on a reply the host doesn't take for a while (drivers/usb/usb_device.c), so a 2 KB read could lose its tail
	// A USB-serial programming cable gets the send check first (sendsData): one whose adapter takes no data fails here,
	// as a cable fault, instead of in a later step as a radio that never answers
	static async open(port, baudRate = 115200) {
		const opening = (p) => within(p, limits.open).then((r) => {
			if (r !== LATE) return;
			note("serial port did not open", `${limits.open} ms`);
			throw new CableError("stalled", `the port did not open within ${Math.round(limits.open / 1000)} s`);
		});
		const openFresh = async (opts) => {
			if (closing.has(port)) await within(closing.get(port), limits.open);
			try {
				await opening(port.open(opts));
			} catch (e) {
				// still open from an earlier connection of this page (the user picked the same radio again): closed and
				// opened afresh, so its settings are these
				if (e?.name !== "InvalidStateError") throw e;
				// a port another stream of this page is reading stays as it is: close() refuses it, and the error stands
				try { await port.close(); } catch { throw e; }
				note("serial port was still open: closed and opened again");
				await opening(port.open(opts));
			}
		};
		if (usbSerialChip(port.getInfo?.()) && !(port instanceof UsbSerialPort)) {
			await openFresh({ baudRate, bufferSize: SEND_CHECK_CHUNK });
			let sent;
			try {
				sent = await sendsData(port, baudRate);
			} finally {
				try {
					if ((await within(port.close(), limits.write)) === LATE) note("serial port did not close after the send check", `${limits.write} ms`);
				} catch (e) { note("serial port did not close after the send check", String(e?.message || e)); }
			}
			if (!sent.ok) {
				note("serial send check failed", `${sent.bytes} of ${SEND_CHECK_BYTES} bytes taken in ${sent.ms} ms`);
				throw new CableError("stalled", `the cable took ${sent.bytes} of ${SEND_CHECK_BYTES} bytes and then nothing more`);
			}
		}
		await openFresh({ baudRate, bufferSize: 65536 });
		const s = new SerialStream(port);
		s.baud = baudRate;
		s.pumping = s.pump();
		return s;
	}

	async pump() {
		let glitches = 0;
		while (!this.closed && this.port.readable) {
			this.reader = this.port.readable.getReader();
			try {
				for (;;) {
					const { value, done } = await this.reader.read();
					if (done) break;
					if (value.length) glitches = 0;
					this.buf = concat(this.buf, value);
					this.received += value.length;
					this.wake();
					if (this.first.length < 16) this.first = concat(this.first, value.subarray(0, 16 - this.first.length));
				}
			} catch (e) {
				// A framing, parity or overrun error or a break (a radio switched on or off with the cable in) ends only
				// this reader: the port gives a fresh readable and reading goes on. Stopping here left every later
				// reply unread ("nothing received"). A lost device has no readable, which ends the loop.
				const soft = SOFT_READ_ERRORS.has(e?.name);
				if (soft) glitches++;
				if (soft) this.lineErrors++;
				if (!this.closed && (!soft || glitches <= GLITCH_BURST || glitches % GLITCH_NOTE === 0))
					note(soft ? `serial read error${glitches > 1 ? ` (${glitches} in a row)` : ""}, reading on` : "serial read stopped", String(e?.message || e));
				if (!soft) break;
			} finally {
				this.reader.releaseLock();
			}
			if (glitches > GLITCH_BURST) await sleep(GLITCH_PAUSE);
		}
		// the device went away (or its port stopped reading): a page that kept this stream would talk to nothing
		if (!this.closed) this.lost = true;
	}

	// A port whose device went away has no writable: that is a lost connection (errorKey), not a TypeError. A write
	// the adapter never takes (its driver hung, its USB endpoint stalled) ends as a cable fault after limits.write
	// and its time on the line, instead of holding the page for good; what is still queued is dropped, and the
	// stream takes no more writes: the cable is opened afresh
	// While a stub passes the cable through (pace), in PACE_CHUNK pieces no faster than pace: some cable drivers keep
	// 115200 when asked for the radio UARTs' 112500, and a long frame 2.3 % fast overflows their FIFOs
	async write(data) {
		if (!this.pace || data.length <= PACE_CHUNK) return this.writeNow(data);
		let due = Date.now();
		for (let i = 0; i < data.length; i += PACE_CHUNK) {
			if (due > Date.now()) await sleep(due - Date.now());
			const part = data.subarray(i, i + PACE_CHUNK);
			await this.writeNow(part);
			due = Math.max(due, Date.now()) + (part.length * 10 * 1000) / this.pace;	// never a catch-up burst
		}
	}

	async writeNow(data) {
		if (this.fault) throw this.fault;
		if (!this.port.writable) throw new DOMException("The device has been lost.", "NetworkError");
		const w = this.port.writable.getWriter();
		this.outUntil = Math.max(Date.now(), this.outUntil) + lineMs(data.length, this.baud);
		try {
			const ms = limits.write + lineMs(data.length, this.baud);
			if ((await within(w.write(data), ms)) === LATE) {
				this.fault = new CableError("stalled", `the cable took no data for ${Math.round(ms / 1000)} s`);
				note("serial write stalled", `${data.length} bytes, ${ms} ms`);
				Promise.resolve(w.abort?.()).catch(() => {});
				throw this.fault;
			}
		} finally {
			try { w.releaseLock(); } catch (e) { /* a writer the abort already let go */ }
		}
	}

	clear() { this.buf = new Uint8Array(0); }

	// Resolves when bytes arrive or after ms, whichever is first: a protocol that waits for a one-byte answer per
	// frame (anytone.js) waits for the data, not for a timer's 4 ms clamp
	arrived(ms) {
		return new Promise((ok) => {
			const done = () => { clearTimeout(timer); this.waiters = (this.waiters || []).filter((w) => w !== done); ok(); };
			const timer = setTimeout(done, ms);
			(this.waiters ||= []).push(done);
		});
	}

	wake() {
		for (const w of this.waiters || []) w();
	}

	take(n) {
		const out = this.buf.slice(0, n);
		this.buf = this.buf.slice(n);
		return out;
	}

	// The port closes only once the pump has let go of its reader: WebSerial refuses to close a port whose stream is
	// still locked, and a port left open fails the next connection with "The port is already open"
	// What was written leaves first (OUT_SETTLE): a port closed with data going out can stop a cable for good. Not after
	// a stalled write: nothing leaves then
	close() {
		const done = this.closeNow().finally(() => { if (closing.get(this.port) === done) closing.delete(this.port); });
		closing.set(this.port, done);
		return done;
	}

	async closeNow() {
		this.closed = true;
		const wait = Math.min(this.outUntil + OUT_SETTLE - Date.now(), OUT_WAIT_MAX);
		if (!this.fault && wait > 0) await sleep(wait);
		try { await this.reader?.cancel(); } catch (e) { /* gone */ }
		// a pump that never ends (a browser that doesn't settle the read) must not hang the page's close
		await Promise.race([this.pumping, sleep(2000)]);
		try { await this.port.close(); } catch (e) { note("serial port did not close", String(e?.message || e)); }
	}

	// Another line rate on the same port (a stub's pass-through, stub.js passTo): Web Serial sets the rate only when a
	// port opens, so what was written leaves first, the pump lets go, and the port opens again at the new rate with
	// what was already read kept
	async setBaud(baudRate) {
		const wait = Math.min(this.outUntil + OUT_SETTLE - Date.now(), OUT_WAIT_MAX);
		if (wait > 0) await sleep(wait);
		this.closed = true;
		try { await this.reader?.cancel(); } catch (e) { /* gone */ }
		await Promise.race([this.pumping, sleep(2000)]);
		try {
			await this.port.close();
			await this.port.open({ baudRate, bufferSize: 65536 });
		} catch (e) {
			// no pump and no port: every later step fails with this at once, as a cable fault, not a silent radio
			this.lost = true;
			this.fault = new CableError("dropped", `the port did not open again at ${baudRate} baud (${e?.message || e})`);
			throw this.fault;
		}
		this.closed = false;
		this.baud = baudRate;
		this.pumping = this.pump();
	}
}

// The send check on a port just opened with a SEND_CHECK_CHUNK buffer: {ok, bytes taken, ms}. Never closes or drains
// the writer: Chromium drains on the browser's main thread, and on an adapter that sends nothing that froze the whole
// browser. A write left pending is aborted instead, which drops it at once.
export async function sendsData(port, baudRate = 115200) {
	const w = port.writable.getWriter();
	const chunk = new Uint8Array(SEND_CHECK_CHUNK).fill(0xFF);
	const t0 = Date.now();
	const until = t0 + lineMs(SEND_CHECK_BYTES, baudRate) + limits.sendCheck;
	let bytes = 0;
	try {
		while (bytes < SEND_CHECK_BYTES) {
			if ((await within(w.write(chunk), Math.max(1, until - Date.now()))) === LATE) break;
			bytes += chunk.length;
		}
	} finally {
		if (bytes < SEND_CHECK_BYTES) await within(Promise.resolve(w.abort?.()), 1000);
		try { w.releaseLock(); } catch (e) { /* a writer the abort already let go */ }
	}
	const ms = Date.now() - t0;
	// a cable that sends gets the burst out before its port is closed (OUT_SETTLE): the queues still hold up to a few KB
	if (bytes >= SEND_CHECK_BYTES) await sleep(Math.max(0, lineMs(SEND_CHECK_BYTES, baudRate) - ms) + OUT_SETTLE);
	return { ok: bytes >= SEND_CHECK_BYTES, bytes, ms };
}

// Between the tries of a codeplug read, in ms: about 13 s of silence in all before it gives up
const CPS_RETRY_WAIT = [300, 1000, 2000, 3000];
const LATE_DRAIN_MS = 10000;	// a late answer to a codeplug read is waited out this long at most
const PROBE_DRAIN_MS = 1500;	// the same for a probe, on whatever port it asks

export class Link {
	constructor(stream, { timeout = 1500 } = {}) {
		this.s = stream;
		this.timeout = timeout;
		this.seq = 0x40;
	}

	async waitFor(test, timeout = this.timeout) {
		const until = Date.now() + timeout;
		for (;;) {
			const r = test(this.s.buf);
			if (r !== undefined) return r;
			if (Date.now() > until) return undefined;
			await moreData(this.s);
		}
	}

	// ---- debug link

	async request(cmd, payload = new Uint8Array(0)) {
		this.seq = (this.seq + 1) & 0xFF;
		const seq = this.seq;
		this.s.clear();
		await this.s.write(frame(cmd, seq, payload));
		const reply = await this.waitFor((buf) => parseFrames(buf).find((f) => f.seq === seq && (f.cmd === (cmd | 0x80) || f.cmd === 0xFF)));
		if (!reply) {
			wire(`cmd 0x${cmd.toString(16)} seq ${seq} len ${payload.length}: no answer`);
			throw new LinkError(`no answer to command 0x${cmd.toString(16)}`);
		}
		this.s.take(reply.end);
		wire(`cmd 0x${cmd.toString(16)} seq ${seq} len ${payload.length}: status ${reply.payload[0]} len ${reply.payload.length}`);
		if (!reply.payload.length || reply.payload[0] !== 0) {
			const satelliteOperation = cmd === CMD.SATELLITE && payload.length ? payload[0] : undefined;
			const operation = satelliteOperation === undefined ? "" :
				` operation 0x${satelliteOperation.toString(16).padStart(2, "0")}` +
				(satelliteOperation === 12 && payload.length >= 6 ?
					` profiles ${payload[4] + 1}-${payload[4] + payload[5]} of ${payload[3]}` : "");
			throw Object.assign(new LinkError(`command 0x${cmd.toString(16)}${operation}: status ${reply.payload[0]}`),
				{ status: reply.payload[0], operation: cmd === CMD.SATELLITE ? payload[0] : undefined });
		}
		return reply.payload.subarray(1);
	}

	async version() {
		const ask = async (...part) => parseKv(new TextDecoder().decode(await this.request(CMD.VERSION, new Uint8Array(part))));
		const v = await ask();
		// off= too long for the reply: the build's keys alone. Firmware from before that request sends the first reply again
		if (v.preset === undefined || v.off !== undefined) return v;
		return { ...v, ...await ask(VERSION_BUILD).catch(() => ({})) };
	}

	// HWOPT LIST (debuglink.md 3.25): [{name, value (-1: none stored), restart, choices, state}]; state ok, ask,
	// restart or hidden (a firmware without the key: ask while nothing is stored, else ok)
	async hwopts() {
		const kv = parseKv(new TextDecoder().decode(await this.request(CMD.HWOPT, new Uint8Array([0]))));
		return Array.from({ length: Number(kv["hwopt.count"] || 0) }, (_, i) => {
			const value = Number(kv[`hwopt.${i}.value`] ?? -1);
			return { name: kv[`hwopt.${i}.name`] || "", value, restart: kv[`hwopt.${i}.restart`] === "1",
				choices: (kv[`hwopt.${i}.choices`] || "").split("|"), state: kv[`hwopt.${i}.state`] || (value < 0 ? "ask" : "ok") };
		});
	}

	// HWOPT SET: store a choice (LinkError status 7 when the radio refuses: transmitting, or the board can't store it)
	async hwoptSet(option, choice) {
		await this.request(CMD.HWOPT, new Uint8Array([1, option, choice]));
	}

	// The crash record from before this start, as a report's lines (crash.js); [] without one, or from a firmware without
	// the crash log. version: this radio's VERSION answer, which says whether it has one
	async crash(version) {
		if (!/\bCRASH_LOG\b/.test(version?.features || "")) return [];
		try {
			return crashLines(parseKv(new TextDecoder().decode(await this.request(CMD.GET_VIEW, new Uint8Array([VIEW_CRASH])))), version);
		} catch (e) {
			return [];	// a report does without it
		}
	}

	// SUPPORT INFO (debuglink.md 3.29): {source, repo, hw.<part>, image.addr, image.size}; null from firmware without
	// the command (status 1 unknown, 4 not built in)
	async support() {
		try {
			return parseKv(new TextDecoder().decode(await this.request(CMD.SUPPORT, new Uint8Array([0]))));
		} catch (e) {
			if (e instanceof LinkError && (e.status === 1 || e.status === 4)) return null;
			throw e;
		}
	}

	// SUPPORT HASH: the firmware image's SHA-256 (hex), at most 32 KB a request so the radio carries on between them;
	// progress(done, size) after each step. null when the radio has no image span or no SUPPORT command
	async imageHash(progress = () => {}) {
		for (let i = 0; i < 4096; i++) {
			let kv;
			try {
				kv = parseKv(new TextDecoder().decode(await this.request(CMD.SUPPORT, new Uint8Array([1]))));
			} catch (e) {
				if (e instanceof LinkError && (e.status === 1 || e.status === 4)) return null;
				throw e;
			}
			if (kv["image.state"] === "done") return kv["image.sha256"] || null;
			if (kv["image.state"] !== "pending") return null;
			progress(Number(kv["image.done"] || 0), Number(kv["image.size"] || 0));
		}
		throw new LinkError("image hash: no end");
	}

	// INFO_CHIP (debuglink.md 3.9), offsets after the status byte
	async chip() {
		const r = await this.request(CMD.INFO_CHIP);
		if (r.length < 28) return null;
		// family: 0 STM32F4, 1 HR_C7000 (no option bytes: rdp to user read 0xFF); firmware before the byte was STM32F4 only
		return { idcode: u32le(r, 0), flashKb: u16le(r, 4), uid: toHex(r.subarray(6, 18)), token: u32le(r, 6), optcr: u32le(r, 18),
			rdp: r[22], wrp: u16le(r, 24), bor: r[26], user: r[27], family: r.length > 28 ? r[28] : 0 };
	}

	// STORAGE INFO (debuglink.md 3.13): whether the settings and journal region is ours, or still holds another
	// firmware's data ("foreign": the radio then refuses every settings save and codeplug write). "none": the region
	// didn't start (unusable flash). "nomap": the radio has no such region (a memory chip too small for the board's flash
	// map: nothing is stored, no codeplug is there and every write is refused). rangeForeign: the ID database's range
	// holds data RadioFoundry didn't write, so the radio offers less room for the database until a claim (false from a
	// build that doesn't send the flags byte). null from a build without the command
	async storageInfo() {
		let r;
		try {
			r = await this.request(CMD.STORAGE, new Uint8Array([0]));
		} catch (e) {
			if (e instanceof LinkError && e.status === DL_UNAVAILABLE) return { region: "nomap", pending: false, rangeForeign: false, settings: null, journal: null, calibration: null };
			if (e instanceof LinkError && !/no answer/.test(e.message)) return null;
			throw e;
		}
		if (r.length < 2) return null;
		const region = ["none", "ours", "foreign"][r[0]] || String(r[0]);
		const range = (o) => (r.length >= o + 8 ? { addr: u32le(r, o), size: u32le(r, o + 4) } : null);
		return { region, pending: !!r[1], rangeForeign: r.length > 26 && !!(r[26] & 1), settings: range(2), journal: range(10), calibration: range(18) };
	}

	// STORAGE CLAIM: the radio erases a foreign region and takes it (some 10 sector erases), or, with the region ours,
	// the foreign blocks of its ID database range; then the poll sees it ours. The token is the chip UID's low word, so
	// only a client that read INFO_CHIP can ask. True once it is ours; false when the claim ended without that
	async storageClaim({ timeout = 20000 } = {}) {
		const chip = await this.chip();
		if (!chip) throw new LinkError("no chip info");
		const before = await this.storageInfo();
		const range = before?.region === "ours";
		await this.request(CMD.STORAGE, concat(new Uint8Array([2]), le32(chip.token)));
		note(range ? "storage range claim sent" : "storage claim sent");
		const until = Date.now() + timeout;
		while (Date.now() < until) {
			await sleep(500);
			const i = await this.storageInfo().catch(() => null);
			if (!range && i?.region === "ours") return true;
			if (range && i && !i.pending) return !i.rangeForeign;
		}
		return false;
	}

	ownUsb() { return isRadioUsb(this.s.port?.getInfo?.()); }

	// READ_MEM (debuglink.md 3.10) in pieces of 1000 bytes, or short ones: internal flash, the bootloader included. A
	// read changes nothing, so a piece whose reply was lost is asked for again (tries in all)
	async readMem(addr, size, tries = 3) {
		const out = new Uint8Array(size), piece = this.ownUsb() ? SHORT_REPLY : 1000;
		for (let done = 0; done < size;) {
			const n = Math.min(piece, size - done), ask = concat(le32(addr + done), new Uint8Array([n & 0xFF, n >> 8]));
			let r;
			for (let i = 1; !r; i++) {
				try {
					r = await this.request(CMD.READ_MEM, ask);
				} catch (e) {
					if (e.status !== undefined || i >= tries) throw e;
				}
			}
			if (r.length !== 4 + n || u32le(r, 0) !== addr + done) throw new LinkError(`READ_MEM answer does not match 0x${(addr + done).toString(16)}`);
			out.set(r.subarray(4), done);
			done += n;
		}
		return out;
	}

	// ---- open-firmware CPS

	// R area addr len: the reply is "R" + length (BE) + data, or "-" when refused. A read changes nothing, so one
	// that went unanswered or came back short is asked again, after the rest of a broken reply has drained. The waits
	// grow: a radio busy for a few seconds (a memory chip erase) must not end a minute-long backup halfway
	// On the radio's own USB port one long reply cut short is enough: from then on they are read in short ones. A reply
	// names no address, so one that may still come for an earlier request has to be over before the next request. probe:
	// a check whether the port answers at all, which a port that never goes quiet holds only briefly
	async cpsRead(area, addr, len, tries = 5, { probe = false } = {}) {
		const long = len > SHORT_REPLY && this.ownUsb();
		if (long && this.shortReplies) return this.cpsReadShort(area, addr, len, tries, probe);
		const most = area === 9 ? 2045 : len;	// the radio info comes in its own length, longer in a later struct version
		const drain = probe ? PROBE_DRAIN_MS : LATE_DRAIN_MS;	// a 46-byte radio info reply ends well inside either
		for (let i = 0; i < tries; i++) {
			if (i) await sleep(CPS_RETRY_WAIT[Math.min(i, CPS_RETRY_WAIT.length) - 1]);
			this.s.clear();
			await this.s.write(concat(new Uint8Array([0x52, area]), be32(addr), new Uint8Array([len >> 8, len & 0xFF])));
			const got = await this.waitFor((buf) => {
				if (buf.length && buf[0] === 0x2D) return null;
				if (buf.length >= 3 && buf[0] === 0x52 && u16be(buf, 1) <= most && buf.length >= 3 + u16be(buf, 1)) return buf.slice(3, 3 + u16be(buf, 1));
				return undefined;
			});
			const part = this.s.buf.length > 0;
			this.s.clear();
			wire(`R ${area} 0x${addr.toString(16)} ${len}: ${got === undefined ? "no answer" : got === null ? "refused" : `${got.length} bytes`}`);
			if (got !== undefined) {
				// a radio that went quiet and came back: the trail keeps it, for the report of a later failure
				if (i) {
					note("codeplug read answered after retries", { addr: `0x${addr.toString(16)}`, tries: i + 1 });
					await this.quiet(300, drain);	// the radio may answer the earlier tries too
				}
				return got;	// null: refused (out of range, not offered)
			}
			if (long && part) {	// no byte at all is a busy radio: asked again as it is
				this.shortReplies = true;
				await this.quiet(300, drain);
				return this.cpsReadShort(area, addr, len, tries, probe);
			}
		}
		await this.quiet(300, drain);	// an answer that comes after the last try is not the next read's
		throw new LinkError(`no answer to a codeplug read at 0x${addr.toString(16)}`);
	}

	// Waits until nothing has come for ms, limit at most
	async quiet(ms = 300, limit = LATE_DRAIN_MS) {
		const until = Date.now() + limit;
		do {
			this.s.clear();
			await sleep(ms);
		} while (this.s.buf.length && Date.now() < until);
		this.s.clear();
	}

	// cpsRead in replies of up to SHORT_REPLY bytes: what the radio gives, up to len; null when it refuses the first
	async cpsReadShort(area, addr, len, tries, probe = false) {
		const parts = [];
		for (let done = 0; done < len;) {
			const got = await this.cpsRead(area, addr + done, Math.min(SHORT_REPLY, len - done), tries, { probe });
			if (!got && !done) return null;
			if (!got?.length) break;
			parts.push(got);
			done += got.length;
		}
		return concat(...parts);
	}

	// The memory chip's size in bytes from the CPS radio info (flashBytes), null when the radio doesn't say
	async flashSize() {
		try {
			return flashBytes(parseRadioInfo(await this.cpsRead(9, 0, RADIO_INFO_LEN, 1, { probe: true }))?.flashId);
		} catch {
			return null;
		}
	}

	// Read [addr, addr + size) of an area in pieces; stops early (and says so) when the radio refuses. RadioFoundry answers up
	// to 32 KB per read, older builds 2045 bytes (open-firmware-cps.md 2.1): each read takes what comes back.
	async cpsDump(area, addr, size, { chunk = 32768, progress = () => {}, signal } = {}) {
		const out = new Uint8Array(size);
		let done = 0;
		while (done < size) {
			if (signal?.aborted) throw new LinkError("stopped");
			const n = Math.min(chunk, size - done);
			const part = await this.cpsRead(area, addr + done, n);
			if (part === null || part.length === 0) return { data: out.subarray(0, done), complete: false };
			out.set(part.subarray(0, n), done);
			done += Math.min(part.length, n);
			progress(done, size);
		}
		return { data: out, complete: true };
	}

	// X 1 (prepare sector), X 2 (merge data), X 3 (commit): one 4 KB sector of the SPI flash
	async cpsWriteSector(addr, data) {
		return this.cpsWriteParts(addr, [[addr, data]]);
	}

	// One sector, changing only the given [addr, bytes] parts (each inside the sector at addr): the radio keeps the
	// sector's other bytes, so a part of a sector the codeplug shares with other data can be written safely. False
	// when a step fails; writeFailure then says which and how ("refused": '-', "no answer")
	async cpsWriteParts(addr, parts) {
		const sector = addr >>> 12;
		const ok = async (req, what) => {
			this.s.clear();
			await this.s.write(req);
			const r = await this.waitFor((buf) => (buf.length >= 1 && buf[0] === 0x2D ? false : buf.length >= 2 ? true : undefined), Math.max(3000, this.timeout));
			this.s.clear();
			const result = r === true ? "ok" : r === false ? "refused" : "no answer";
			wire(`${what}: ${result}`);
			if (r !== true) this.writeFailure = { what, result };
			return r === true;
		};
		this.writeFailure = null;
		if (!await ok(new Uint8Array([0x58, 1, sector >> 16, (sector >> 8) & 0xFF, sector & 0xFF]), `X 1 sector 0x${addr.toString(16)}`)) return false;
		for (const [a, data] of parts) {
			for (let o = 0; o < data.length; o += 1024) {
				const part = data.subarray(o, o + 1024);
				if (!await ok(concat(new Uint8Array([0x58, 2]), be32(a + o), new Uint8Array([part.length >> 8, part.length & 0xFF]), part), `X 2 0x${(a + o).toString(16)} ${part.length}`)) return false;
			}
		}
		return ok(new Uint8Array([0x58, 3]), "X 3 commit");
	}

	async cpsClose() {
		this.s.clear();
		await this.s.write(new Uint8Array([0x43, 5]));
		await this.waitFor((buf) => (buf.length ? true : undefined), 500);
		this.s.clear();
	}
}

// Ask a running RadioFoundry radio what it is. Returns null when nothing answers.
export async function probe(link) {
	try {
		const v = await link.version();
		let chip = null;
		try { chip = await link.chip(); } catch (e) { /* older firmware */ }
		setCrash(await link.crash(v), chip?.uid ? `${v.board} ${chip.uid}` : null);	// no chip ID: a radio not told apart
		return { board: v.board, git: v.git, codec: v.codec, features: v.features || "", display: v.display, version: v, chip };
	} catch (e) {
		link.probeError = e;
		return null;
	}
}

// Ports this site was granted before and that are plugged in now (the browser's chooser marks them paired), as a
// chooser with these filters would list them
export async function grantedPorts(filters) {
	if (!serialSupported()) return [];
	return (await serialApi().getPorts()).filter((p) => {
		const i = p.getInfo();
		return filters.some((f) => i.usbVendorId === f.usbVendorId && (f.usbProductId === undefined || i.usbProductId === f.usbProductId));
	});
}

// The granted ports that can be the one at `last` ({port, info}) after its device went away: that port itself first, then
// the others with its USB IDs (a second cable of the same kind looks the same, so the caller checks what answers)
export async function returnedPorts(filters, { port = null, info = {} }) {
	const same = (await grantedPorts(filters)).filter((p) => {
		const i = p.getInfo();
		return i.usbVendorId === info.usbVendorId && i.usbProductId === info.usbProductId;
	});
	return same.sort((a, b) => (b === port) - (a === port));
}

// The chooser came too late for its click (choosePort): the next click goes straight to it, or the same checks would
// spend that click too
let straightToChooser = false;
export async function choosePort(options) {
	try {
		return await serialApi().requestPort(options);
	} catch (e) {
		if (browserErrorKey(e) === "flash.err.gesture") straightToChooser = true;
		throw e;
	}
}

// A granted port (grantedPorts) whose radio answers, so the page needs no chooser: want(probe) says whether it's the
// radio expected. {stream, port, probe}, or null (none answered, the page shows the chooser). The probe is short: the
// chooser opens only within a few seconds of the click that asked for it
// A cable that fails its send check (SerialStream.open) is the answer when no other port is: its CableError is thrown,
// so the page says what to do instead of opening it once more
// Two radios that answer are the user's to choose between: null. The same chip UID on two ports (a radio on its USB and
// on a programming cable) is one radio. The ports after the first radio are asked all at once and only for a moment
// (limits.others), so a cable that is slow or never opens can't hold up a radio that answered
export async function knownRadioPort(filters, want = () => true) {
	if (straightToChooser) {
		straightToChooser = false;
		return null;
	}
	const ports = await grantedPorts(filters);
	let stuck = null;
	for (const [i, port] of ports.entries()) {
		let stream;
		try {
			stream = await SerialStream.open(port);
		} catch (e) {
			if (e instanceof CableError) stuck = e;
			continue;	// held by another tab or program, or a cable that sends nothing
		}
		const p = await probe(new Link(stream, { timeout: 700 }));
		if (p && want(p)) {
			const others = await Promise.all(ports.slice(i + 1).map((x) => within(radioOn(x), limits.others)));
			if (!others.some((o) => o && o !== LATE && want(o) && !(o.chip?.uid && o.chip.uid === p.chip?.uid))) return { stream, port, probe: p };
			note("two known radios answer: the user chooses");
			try { await stream.close(); } catch { /* gone */ }
			return null;
		}
		try { await stream.close(); } catch { /* gone */ }
	}
	if (stuck) throw stuck;
	return null;
}

// Which radio answers on a port, {board, chip}, or null. The port is closed again whenever this ends, also after the
// caller stopped waiting. Not probe(): the crash record it keeps for a report belongs to the radio the page uses
async function radioOn(port) {
	let stream;
	try {
		stream = await SerialStream.open(port);
	} catch {
		return null;
	}
	try {
		const link = new Link(stream, { timeout: 700 });
		const { board } = await link.version();
		return { board, chip: await link.chip().catch(() => null) };
	} catch {
		return null;
	} finally {
		try { await stream.close(); } catch { /* gone */ }
	}
}

// Why a probe got no answer, for the message and the error report: what failed, and what the port gave meanwhile
// (first: with 0x, because diag.scrub() takes 6 to 8 bare digits for an ID).
// kind "silent": nothing at all (the wrong port, a radio that is off, a cable not plugged in fully); "link": debug
// link frames that weren't the reply (RadioFoundry, but the exchange failed); "other": bytes that aren't the debug
// link, so something else answers there, most often a radio still on its original firmware
export function silence(link) {
	const s = link.s || {};
	const first = s.first || new Uint8Array(0);
	const kind = !s.received ? "silent" : first[0] === SOF1 && first[1] === SOF2 ? "link" : "other";
	return { kind, cause: link.probeError ? String(link.probeError.message || link.probeError) : null,
		received: s.received ?? null, first: first.length ? `0x${toHex(first)}` : null };
}

// The open-firmware CPS's radio info (open-firmware-cps.md 4: area 9, little endian): {structVersion, radioType, git,
// built, flashId, features}, or null when the bytes aren't that structure. Checked field by field, so a reply of another
// protocol that happens to start with "R" isn't taken for it. The revision or the build date must be there: our shim
// (core/cps/cps_openfw.c) always fills the revision ("unknown" without git) and leaves the date empty when built
// without git, so all zeros after the struct version is not that structure
export const RADIO_INFO_LEN = 46;
// The memory chip's size from the radio info's flash part id, whose low byte is the JEDEC capacity code (log2 of the
// size: 0x4018 is 16 MB); null when the radio gives none
export function flashBytes(flashId) {
	const code = (flashId ?? 0) & 0xFF;
	return code >= 0x10 && code <= 0x1C ? 2 ** code : null;
}

export function parseRadioInfo(b) {
	if (!b || b.length < 40) return null;
	// ASCII, NUL padded: printable characters, then only NULs
	const text = (o, n) => {
		const f = b.subarray(o, o + n);
		const end = f.indexOf(0) < 0 ? n : f.indexOf(0);
		if (f.subarray(0, end).some((c) => c < 0x20 || c > 0x7E) || f.subarray(end).some((c) => c !== 0)) return null;
		return String.fromCharCode(...f.subarray(0, end));
	};
	const structVersion = u32le(b, 0), radioType = u32le(b, 4), git = text(8, 16), built = text(24, 16);
	if (structVersion < 1 || structVersion > 15 || radioType > 63 || git === null || built === null) return null;
	if (!git && !built) return null;
	if (built && !/^\d{8,14}$/.test(built)) return null;
	return { structVersion, radioType, git, built, flashId: b.length >= 44 ? u32le(b, 40) : null,
		features: b.length >= 46 ? u16le(b, 44) : null };
}

// A radio whose port refused the debug link probe with the open-firmware CPS's "-" (open-firmware-cps.md 2: the reply to
// any request it doesn't know) is asked for its radio info, a read that changes nothing on the radio; never a C control
// command (some save settings or restart the radio). The info, or null when the port isn't that protocol. A
// RadioFoundry build with the CPS shim but without the debug link (CONFIG_DEBUGLINK=n) answers the same way
export async function openFirmwareInfo(link) {
	const first = link.s?.first;
	if (silence(link).kind !== "other" || first?.[0] !== 0x2D) return null;
	try {
		return parseRadioInfo(await link.cpsRead(9, 0, RADIO_INFO_LEN, 1, { probe: true }));
	} catch (e) {
		return null;
	}
}

// Whether a radio that answers like another open firmware runs the RadioFoundry build just written (manifest: its
// manifest), so without the debug link: the build's feature list leaves DEBUGLINK out. A build with DEBUGLINK answers
// over the debug link, so a radio that doesn't runs something else. Only when the features aren't known (a local image:
// "") does the revision decide: the radio info carries the version the Makefile stamps (8 hex digits and maybe
// "-dirty"), and that build's commit is the one just written. A build of unknown features and another commit can't be
// told from another open firmware
export function writtenWithoutLink(info, manifest) {
	if (!info || !manifest) return false;
	const feats = String(manifest.features || "").split(",").filter(Boolean);
	if (feats.length) return !feats.includes("DEBUGLINK");
	const head = String(info.git || "").split("-")[0].toLowerCase();
	return /^[0-9a-f]{7,}$/.test(head) && String(manifest.git || "").toLowerCase().startsWith(head);
}

// silence(), told apart further where the port can be asked: kind "openfw" for a radio on another open firmware (one that
// answers the open-firmware CPS protocol), with its radio type and revision. A RadioFoundry build without the debug link
// answers the same way; written: the manifest of the build just written, so that it is told apart (kind
// "rfoundry-nodebug") right after installing it
export async function whyNoAnswer(link, { written = null } = {}) {
	const why = silence(link);
	const info = await openFirmwareInfo(link);
	if (!info) return why;
	return { ...why, kind: writtenWithoutLink(info, written) ? "rfoundry-nodebug" : "openfw", radioType: info.radioType, git: info.git };
}

// The message for whyNoAnswer()'s kind (site/i18n/en.json)
export function noAnswerKey(why) {
	return { openfw: "flash.err.openfw", "rfoundry-nodebug": "flash.err.rfoundry_nodebug", other: "flash.err.not_rfoundry" }[why?.kind]
		|| "flash.err.no_answer";
}
