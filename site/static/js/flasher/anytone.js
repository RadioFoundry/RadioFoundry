// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AnyTone update mode (radios.json flash.backend "anytone-update"): the radio's own firmware update protocol on the
// radio's USB serial port at 921600 baud, which the bootloader runs when the radio is turned on with the board's keys
// held. A port of rfoundry's anytone.py: the same frames, the same checks. No DOM
// here, so the Node tests can use it (site/tests/anytone.test.mjs).
//
// The radio names its model when asked (02), and the name differs by MCU: the board's flash-boards.json anytone_models
// map the names to [hardware] variants codes. The page writes a vendor firmware set only to
// a radio whose model its .spi names, and RadioFoundry only to a variant that runs this board's image.

import { u32le, sleep } from "./bytes.js";

export class AnytoneError extends Error {}

export const ACK = 0x06, NAK = 0x15, DATA = 0x01;
export const BAUD = 921600;
export const HELLO = new TextEncoder().encode("UPDATE");
export const HELLO_REPLY = Uint8Array.of(0x51, 0x58, ACK);	// "QX", ACK: the radio's answer (PROGRAM, END)
export const IDENTIFY = Uint8Array.of(0x02), IDENTIFY_LEN = 16;
export const FINISH = Uint8Array.of(0x18);
export const CHUNK = 32, FRAME_LEN = 40;
export const RETRIES = 3;
export const TIMEOUT = 2000;			// ms for each answer
// The radio's PC mode, with the radio on and running its original firmware: the codeplug is read before the
// install (docs/spec/codeplug-stock-anytone.md)
export const PROGRAM = new TextEncoder().encode("PROGRAM"), END = new TextEncoder().encode("END");
export const READ = 0x52, READ_REPLY = 0x57, READ_MAX = 16;
const SPI_HEADER = 14, SPI_MODEL_LEN = 8, SPI_MODEL2 = SPI_HEADER + 12;
const SET_SPAN_MAX = 16 << 20; // more than any radio's flash: a damaged .CDI must not size a huge image
const CDI_ENTRY = 278;

const ascii = (b) => String.fromCharCode(...b);
const hexs = (b) => (b?.length ? [...b].map((x) => x.toString(16).padStart(2, "0")).join("") : "nothing");

// One data frame: 01, the address (LE), 32 bytes (zero padded), the 16-bit LE sum of bytes 1..36, 06
export function frame(addr, chunk) {
	if (chunk.length > CHUNK) throw new RangeError(`a frame carries at most ${CHUNK} bytes`);
	const f = new Uint8Array(FRAME_LEN);
	f[0] = DATA;
	f[1] = addr & 0xFF; f[2] = (addr >>> 8) & 0xFF; f[3] = (addr >>> 16) & 0xFF; f[4] = (addr >>> 24) & 0xFF;
	f.set(chunk, 5);
	let sum = 0;
	for (let i = 1; i < 37; i++) sum += f[i];
	f[37] = sum & 0xFF;
	f[38] = (sum >>> 8) & 0xFF;
	f[39] = ACK;
	return f;
}

export const framesNeeded = (n) => Math.ceil(n / CHUNK);

// One read: 'R', the memory address (big-endian), the count
export function readRequest(addr, n) {
	if (!(n > 0 && n <= READ_MAX)) throw new RangeError(`a read asks for 1 to ${READ_MAX} bytes`);
	return Uint8Array.of(READ, (addr >>> 24) & 0xFF, (addr >>> 16) & 0xFF, (addr >>> 8) & 0xFF, addr & 0xFF, n);
}

const sum8 = (b) => b.reduce((a, x) => (a + x) & 0xFF, 0);

// The radio's answer to a read: 'W', address, count, data, the 8-bit sum of those, 06 (the fake's, and the tests')
export function readReply(addr, data) {
	const r = new Uint8Array(data.length + 8);
	r.set(readRequest(addr, data.length));
	r[0] = READ_REPLY;
	r.set(data, 6);
	r[r.length - 2] = sum8(r.subarray(1, r.length - 2));
	r[r.length - 1] = ACK;
	return r;
}

// The data of the answer to readRequest(addr, n), or AnytoneError
export function parseRead(addr, n, r) {
	const at = `0x${(addr >>> 0).toString(16)}`;
	if (r?.length !== n + 8 || r[0] !== READ_REPLY || r[r.length - 1] !== ACK) throw new AnytoneError(`the radio's answer to a read at ${at} is malformed: ${hexs(r)}`);
	const got = ((r[1] << 24) | (r[2] << 16) | (r[3] << 8) | r[4]) >>> 0;
	if (got !== addr >>> 0 || r[5] !== n) throw new AnytoneError(`the radio answered a read at ${at} with 0x${got.toString(16)}`);
	if (sum8(r.subarray(1, r.length - 2)) !== r[r.length - 2]) throw new AnytoneError(`bad sum in the answer to a read at ${at}`);
	return r.slice(6, r.length - 2);
}

// {model, hw, version} from the 16-byte answer to 02: 'I', the model (7 bytes, NUL padded), the hardware byte, the
// version (4 bytes), 00 00 06
export function parseIdentify(r) {
	if (r?.length !== IDENTIFY_LEN || r[0] !== 0x49 || r[15] !== ACK) throw new AnytoneError(`the radio's identity answer is malformed: ${hexs(r)}`);
	const name = r.subarray(1, 8);
	const end = name.indexOf(0);
	return { model: ascii(end < 0 ? name : name.subarray(0, end)).trim(), hw: r[8], version: ascii(r.subarray(9, 13)) };
}

// ---------------------------------------------------------------------------------------------------------------
// which radio, which image. board: a flash-boards.json board; radio: its radios.json entry (variants)

// The variant code whose model names include `model`, or null
export function variantOf(board, model) {
	for (const [code, names] of Object.entries(board?.anytone_models || {})) if (names.includes(model)) return code;
	return null;
}

// The variant code a firmware set is for: the first of its .spi's model names that a variant answers to, or null
export const setVariant = (board, models) => (models || []).map((m) => variantOf(board, m)).find(Boolean) || null;

// The radios.json variant entry of a code
const variantEntry = (radio, code) => (radio?.variants || []).find((v) => v.code === code) || null;
export const variantLabel = (radio, code) => { const v = variantEntry(radio, code); return v ? `${code} (${v.name})` : code; };

// What a radio that answered `model` means for a task ("install" | "restore"), as rfoundry's check_install and
// check_restore judge it. chosen: the variant code the user picked, or null; spiModels: the restore set's .spi names,
// which must include the model or a name the board's anytone_sets give it.
// {ok, code, why, text}: why is "unknown" (not this board's radio), "mismatch" (the user picked another variant),
// "no_image" (no RadioFoundry image for the variant: restore only), "other_board" (the variant takes another board's
// image, `board` its id) or "wrong_set" (the set is for another model)
export function judge({ board, radio, model, task, chosen = null, spiModels = null }) {
	const code = variantOf(board, model);
	const all = Object.values(board?.anytone_models || {}).flat().join(", ");
	if (!code) return { ok: false, code, why: "unknown", text: `the radio answers model ${JSON.stringify(model)}, which is not a ${board?.name} (known: ${all})` };
	if (chosen && chosen !== code)
		return { ok: false, code, why: "mismatch", text: `you picked ${variantLabel(radio, chosen)}, but the radio answers model ${model}: it is ${variantLabel(radio, code)}` };
	if (task === "install") {
		const why = variantEntry(radio, code)?.blocked;
		if (why) return { ok: false, code, why: "blocked", text: `the radio is ${variantLabel(radio, code)}, and ${why}` };
		// a radio without variants runs its own board's image
		const runs = radio?.variants?.length ? variantEntry(radio, code)?.runs?.board || null : board.id;
		if (runs && runs !== board.id) return { ok: false, code, why: "other_board", board: runs, text: `the radio is ${variantLabel(radio, code)}, which takes the ${runs} image, not the ${board.id} one` };
		if (runs !== board.id) return { ok: false, code, why: "no_image", text: `the radio is ${variantLabel(radio, code)}, which RadioFoundry has no image for. Its original firmware can still be written back` };
	} else if (![model, ...(board?.anytone_sets?.[model] || [])].some((n) => (spiModels || []).includes(n)))
		return { ok: false, code, why: "wrong_set", text: `this firmware is for ${(spiModels || []).join(" or ") || "no model"}, the radio answers ${model} (${variantLabel(radio, code)}): refused` };
	return { ok: true, code, why: null, text: "" };
}

// ---------------------------------------------------------------------------------------------------------------
// files: the vendor's firmware set

// The model names of a .spi file (its two 8-byte fields), blanks dropped
export function spiModels(spi) {
	const out = [];
	for (const at of [SPI_HEADER, SPI_MODEL2]) {
		const f = spi.subarray(at, at + SPI_MODEL_LEN);
		const end = f.indexOf(0);
		const name = ascii(end < 0 ? f : f.subarray(0, end)).trim();
		if (name && !out.includes(name)) out.push(name);
	}
	return out;
}

// {addr, image, models} of a vendor firmware set's three files ({cdd, cdi, spi} bytes). A .CDI of several images (one
// per flash region) gives one image from the first, the gaps between them erased (0xFF)
export function stockSet({ cdd, cdi, spi }) {
	if (!cdd || !cdi || !spi) throw new AnytoneError("a firmware set needs its .CDD, .CDI and .spi files");
	if (!cdi.length || cdi.length % CDI_ENTRY) throw new AnytoneError(`the .CDI holds ${cdi.length} bytes, not whole firmware image entries`);
	const parts = [];
	for (let at = 0; at < cdi.length; at += CDI_ENTRY) {
		const a = u32le(cdi, at + 256), len = u32le(cdi, at + 260), off = u32le(cdi, at + 264);
		const data = cdd.slice(off, off + len);
		if (!len || data.length !== len) throw new AnytoneError(`the .CDD is shorter than its .CDI says (${len} bytes from ${off})`);
		parts.push({ a, data });
	}
	parts.sort((x, y) => x.a - y.a);
	const addr = parts[0].a, last = parts.at(-1);
	if (last.a - addr > SET_SPAN_MAX) throw new AnytoneError("the .CDI's images are too far apart for one radio's flash");
	const image = new Uint8Array(last.a + last.data.length - addr).fill(0xff);
	let end = addr;
	for (const { a, data } of parts) {
		if (a < end) throw new AnytoneError(`the .CDI's images overlap at 0x${a.toString(16).toUpperCase().padStart(8, "0")}`);
		image.set(data, a - addr);
		end = a + data.length;
	}
	const models = spiModels(spi);
	if (!models.length) throw new AnytoneError("the .spi names no radio model");
	return { addr, image, models };
}

// Sort picked files into the set: {cdd, cdi, spi, names} by extension; the .CDD is the largest of the three
export function sortSet(files) {
	const out = { names: {} };
	for (const f of files) {
		const ext = (f.name.match(/\.(cdd|cdi|spi)$/i)?.[1] || "").toLowerCase();
		if (ext) { out[ext] = f.data; out.names[ext] = f.name; }
	}
	return out;
}

// The image must sit in the application area, up to `end`: the board's flash_end, and for a restore its restore_end (the
// original firmware can be larger than flash_end)
export function checkFits(board, addr, data, end = board.flash_end) {
	if (addr !== board.app_base || !data.length || addr + data.length > end)
		throw new AnytoneError(`the image (${data.length} bytes at 0x${addr.toString(16)}) doesn't fit the application area 0x${board.app_base.toString(16)}..0x${end.toString(16)}`);
}

// ---------------------------------------------------------------------------------------------------------------
// the radio, on a stream (SerialStream, or fakeanytone.js's)

export class AnytoneUpdate {
	// hello: the board's anytone_hello, the word that opens its update mode (UPDATE, or PROGRAM)
	constructor(stream, { log = () => {}, timeout = TIMEOUT, retries = RETRIES, hello = "UPDATE" } = {}) {
		this.hello_ = hello;
		this.s = stream;
		this.log = log;
		this.timeout = timeout;
		this.retries = retries;
	}

	async readExact(n, timeout = this.timeout) {
		const end = Date.now() + timeout;
		while (this.s.buf.length < n && Date.now() < end) {
			if (this.s.arrived) await this.s.arrived(Math.max(1, end - Date.now()));
			else await sleep(1);
		}
		return this.s.take(n);
	}

	async hello() {
		this.s.clear();
		await this.s.write(this.hello_ === "UPDATE" ? HELLO : new TextEncoder().encode(this.hello_));
		// The bootloader answers with the ACK alone (seen on a radio, bootloader V100); QX before it is taken as well.
		// An update mode opened by PROGRAM answers the ACK alone: QX is the PC mode's answer, the radio running normally
		let r = await this.readExact(1);
		if (r.length === 1 && r[0] === HELLO_REPLY[0]) r = Uint8Array.of(r[0], ...await this.readExact(HELLO_REPLY.length - 1));
		const ok = (r.length === 1 && r[0] === ACK) || (this.hello_ === "UPDATE" && r.length === 3 && r.every((b, i) => b === HELLO_REPLY[i]));
		if (!ok)
			throw new AnytoneError(`no answer to ${this.hello_} (${hexs(r)}): is the radio in update mode?`);
	}

	async identify() {
		await this.s.write(IDENTIFY);
		return parseIdentify(await this.readExact(IDENTIFY_LEN));
	}

	// Every frame of data from addr, each acknowledged (a NAK or no answer: sent again, up to retries), then the
	// finish. onFrame(done, total); signal: an AbortSignal that stops between frames. Returns the frames written.
	async write(addr, data, { onFrame = () => {}, signal } = {}) {
		const total = framesNeeded(data.length);
		for (let i = 0; i < total; i++) {
			if (signal?.aborted) throw new AnytoneError(`stopped after ${i} of ${total} frames: the radio stays in update mode, write again`);
			const f = frame(addr + i * CHUNK, data.subarray(i * CHUNK, (i + 1) * CHUNK));
			let r = null;
			for (let k = 0; k < this.retries; k++) {
				// No answer in time: one may still come. Wait until the radio is quiet for a timeout and drop what came,
				// or a late ACK would be taken for the next frame's
				if (k && !r.length) while ((await this.readExact(1)).length);
				await this.s.write(f);
				r = await this.readExact(1);
				if (r.length === 1 && r[0] === ACK) break;
				if (k < this.retries - 1) this.log(`frame at 0x${(addr + i * CHUNK).toString(16)}: ${r.length ? (r[0] === NAK ? "NAK" : hexs(r)) : "no answer"}, sent again`);
			}
			if (!(r.length === 1 && r[0] === ACK))
				throw new AnytoneError(`the radio refused the frame at 0x${(addr + i * CHUNK).toString(16)} ${this.retries} times (${r.length ? (r[0] === NAK ? "NAK" : hexs(r)) : "no answer"}): the radio stays in update mode, write again`);
			onFrame(i + 1, total);
		}
		await this.s.write(FINISH);
		const r = await this.readExact(1);
		// Every frame was confirmed: a radio that restarts at once drops the port before its last ACK (seen on a
		// radio). The image is in; only a radio that stays and says nothing has failed
		if (r.length === 0 && this.s.lost) {
			this.log("the radio restarted before it confirmed the end of the write: every frame was confirmed");
			return total;
		}
		if (!(r.length === 1 && r[0] === ACK)) throw new AnytoneError("the radio didn't confirm the end of the write");
		return total;
	}
}

// The radio's PC mode on a stream: read its memory, then END (the radio restarts)
export class AnytoneProgram extends AnytoneUpdate {
	async hello() {
		this.s.clear();
		await this.s.write(PROGRAM);
		const r = await this.readExact(HELLO_REPLY.length);
		if (r.length !== 3 || r.some((b, i) => b !== HELLO_REPLY[i]))
			throw new AnytoneError(`no answer to PROGRAM (${hexs(r)}): is the radio on, running its original firmware?`);
	}

	// n bytes from addr, READ_MAX at a time, each read asked again on a bad answer. onBytes(done, n); signal stops it
	async read(addr, n, { onBytes = () => {}, signal } = {}) {
		const out = new Uint8Array(n);
		for (let done = 0; done < n;) {
			if (signal?.aborted) throw new AnytoneError("stopped");
			const k = Math.min(READ_MAX, n - done), a = addr + done;
			let err = null;
			for (let i = 0; i < this.retries; i++) {
				this.s.clear();
				await this.s.write(readRequest(a, k));
				try {
					out.set(parseRead(a, k, await this.readExact(k + 8)), done);
					err = null;
					break;
				} catch (e) {
					err = e;
				}
			}
			if (err) throw err;
			done += k;
			onBytes(done, n);
		}
		return out;
	}

	// Leave the PC mode; the radio answers, then restarts
	async end() {
		await this.s.write(END);
		const r = await this.readExact(HELLO_REPLY.length);
		return r.length === 3 && r.every((b, i) => b === HELLO_REPLY[i]);
	}
}
