// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Baofeng serial updater, a radio's own update mode on the programming cable (a board's radios.json
// flash.update_mode "baofeng"; entered by holding the board's flash.bootloader keys at power-on). The protocol is
// docs/spec/hardware-dm32.md 13.2; this is a port of tools/serial_loader.py's Flasher, byte for byte the same on the
// wire (site/tests/bfloader.test.mjs compares the two). The loader erases the whole application area, the codec slot
// included, before it takes the first block, and never writes itself, so update mode stays whatever is written.

import { sleep } from "./bytes.js";
import { crc16 } from "./link.js";
import * as protect from "./protect.js";

export class BfError extends Error {}

export const ACK = 0x06, CRC_REQ = 0x43, SOH = 0x01, STX = 0x02, EOT = 0x04, CAN = 0x18, START = 0x31, ABORT = 0x41;
export const BLOCK = 1024;
export const HEADER_BLOCK = 128;
export const STEP_TIMEOUT = 2000;	// steps 1-6 and every 1 KB block
export const ERASE_TIMEOUT = 30000;	// step 7: the radio erases the application area (up to about 15 s)
export const RETRIES = 4;		// resends of a block the radio didn't take, while the loader still answers
export const RUNS = 4;			// writes from the erase on, when the loader ended the transfer
export const ECHO_AFTER = 20000;	// ms of nothing but this page's own byte coming back before listen() says so
export const QUIET = 1000;		// ms of silence after which the loader no longer waits for the rest of a block

// CRC-16/XMODEM: link.js's CRC-16 from an initial value of 0
export const xmodem = (data) => crc16(data, 0);

const hexs = (b) => (b?.length ? [...b].map((x) => x.toString(16).toUpperCase().padStart(2, "0")).join(" ") : "nothing");
const text = (b) => String.fromCharCode(...b);

export const blocksNeeded = (size) => Math.ceil(size / BLOCK);

// Step 7's 128-byte block: name, NUL, decimal size in ASCII, zero padded (the radio uses neither)
export function headerBlock(name, size) {
	const base = String(name).split(/[\\/]/).pop();
	const n = [...base].slice(0, HEADER_BLOCK - 16).map((ch) => (ch.charCodeAt(0) < 128 ? ch.charCodeAt(0) : 0x3F));
	const body = [...n, 0, ...[...String(size)].map((ch) => ch.charCodeAt(0))];
	const out = new Uint8Array(HEADER_BLOCK);
	out.set(body);
	return out;
}

// Step 8's frame after the 0x02 / 0x43 exchange: block number, its complement, 1024 bytes (zero padded), CRC big endian
export function dataFrame(n, chunk) {
	const data = new Uint8Array(BLOCK);
	data.set(chunk);
	const crc = xmodem(data);
	const out = new Uint8Array(2 + BLOCK + 2);
	out[0] = n & 0xFF;
	out[1] = 0xFF - (n & 0xFF);
	out.set(data, 2);
	out[2 + BLOCK] = crc >> 8;
	out[3 + BLOCK] = crc & 0xFF;
	return out;
}

// Problems that stop a write before anything is sent (serial_loader.check_image). appMax: everything the loader may
// write, from the application start to the end of the program flash
export function checkImage(raw, appMax) {
	if (!raw?.length) throw new BfError("the image is empty");
	if (raw.length > appMax) throw new BfError(`the image is ${raw.length} bytes: it does not fit the application area (${appMax} bytes)`);
	const head = raw.subarray(0, 16);
	if (head.every((b) => b === 0xFF) || head.every((b) => b === 0)) throw new BfError("the image starts with 16 blank bytes: not an application");
}

export class BfLoader {
	// id: the string the board's loader answers at step 3 (c7000.boards.<id>.bootloader_id); appMax as checkImage's
	// appStart, protect: where the area the loader erases starts (a program flash offset) and the board's protected
	// regions; a protected region in that area refuses every write
	constructor(stream, { id, appMax, appStart = 0, protect = [], log = () => {}, stepTimeout = STEP_TIMEOUT, eraseTimeout = ERASE_TIMEOUT, retries = RETRIES, runs = RUNS, quiet = QUIET, poll = 1000, echoAfter = ECHO_AFTER } = {}) {
		this.s = stream;
		this.id = new TextEncoder().encode(id || "");
		this.appMax = appMax;
		this.appStart = appStart;
		this.protect = protect || [];
		this.log = log;
		this.stepTimeout = stepTimeout;
		this.eraseTimeout = eraseTimeout;
		this.retries = retries;
		this.runs = runs;
		this.quiet = quiet;
		this.echoAfter = echoAfter;
		this.onEcho = () => {};
		this.poll = poll;
		// steps 1-3 done: the loader waits for step 4. It answers them once per power-on and then ignores step 1 until it
		// is switched off (hardware-dm32.md 13.2), so this instance, not a new one, must go on to the write
		this.ready = false;
		this.identity = null;
	}

	// What arrived, up to n bytes, once n are there or the time is up (serial_loader read_exact). It wakes on the data:
	// the timers of a tab in the background run once a second, and the loader doesn't wait that long for a block
	async readExact(n, timeout) {
		const end = Date.now() + timeout;
		while (this.s.buf.length < n && Date.now() < end) await this.more(end - Date.now());
		return this.s.take(n);
	}

	more(ms) { return this.s.arrived ? this.s.arrived(Math.max(1, ms)) : sleep(2); }

	// Wait until the loader has been silent for `quiet` ms, and drop what came
	async settle() {
		const end = Date.now() + 5 * this.quiet;
		let last = Date.now();
		while (Date.now() - last < this.quiet && Date.now() < end) {
			if (this.s.buf.length) {
				this.s.clear();
				last = Date.now();
			}
			await this.more(this.quiet - (Date.now() - last));
		}
		this.s.clear();
	}

	async exchange(step, send, want, { timeout = this.stepTimeout, what = "" } = {}) {
		if (send) await this.s.write(Uint8Array.from(send));
		const got = await this.readExact(want.length, timeout);
		if (got.length === want.length && got.every((b, i) => b === want[i])) return;
		if (!got.length) throw new BfError(`step ${step}${what}: no answer within ${Math.round(timeout / 1000)} s. Is the radio in its update mode? Switch it off and on again with the keys held, and check the cable is pushed fully into the radio`);
		throw new BfError(`step ${step}${what}: the radio answered ${hexs(got)}, expected ${hexs(want)}`);
	}

	// Steps 2 and 3, after step 1 was acknowledged: the loader's ID must be this board's
	async identify() {
		await this.exchange(2, [0x4D, 0, 0, 0, 1], [0x4D, 0x01, this.id.length]);
		const got = await this.readExactAfter([ACK], this.id.length);
		if (got.length === this.id.length && got.every((b, i) => b === this.id[i])) {
			this.ready = true;
			return (this.identity = { id: text(this.id) });
		}
		if (!got.length) throw new BfError(`step 3 (model): no answer within ${Math.round(this.stepTimeout / 1000)} s`);
		throw new BfError(`step 3 (model): the radio's loader is ${JSON.stringify(text(got))}, not ${text(this.id)}: this is another radio`);
	}

	async readExactAfter(send, n) {
		await this.s.write(Uint8Array.from(send));
		return this.readExact(n, this.stepTimeout);
	}

	// Steps 1-3 as serial_loader's handshake: step 1 a few times (the radio may still be starting), and an answer other
	// than the acknowledgement means the radio runs its firmware, not the loader
	async hello() {
		if (this.ready) return this.identity;
		this.s.clear();
		for (let attempt = 0; attempt < 3; attempt++) {
			await this.s.write(Uint8Array.of(0x52));
			const got = await this.readExact(1, this.stepTimeout);
			if (got.length === 1 && got[0] === ACK) return this.identify();
			if (got.length) throw new BfError(`step 1: the radio answered ${hexs(got)}, expected 06. If the screen is on, the radio runs its firmware, not its update mode`);
		}
		throw new BfError("step 1: no answer. Is the radio in its update mode?");
	}

	// Listen for update mode while the user switches the radio on with the keys held: step 1 again and again until the
	// loader acknowledges, then steps 2 and 3. Anything else that answers (the boot ROM's greeting, a firmware) is
	// passed over. Nothing in the radio changes before step 7's erase.
	// A line that nothing drives (the radio off, the plug not fully in) can give step 1's own byte back. The loader never
	// answers with it. A radio that is switched on ends it, so it is no error at first: onEcho(true) once it has lasted
	// echoAfter, onEcho(false) when it ends. this.echoing: the last answer was that byte
	async listen(timeout, { signal } = {}) {
		if (this.ready) return this.identity;	// found already: step 1 again would go unanswered
		const until = Date.now() + timeout;
		let other = false, since = 0, told = false;
		this.echoing = false;
		while (Date.now() < until) {
			if (signal?.aborted) throw new BfError("stopped");
			this.s.clear();
			await this.s.write(Uint8Array.of(0x52));
			const got = await this.readExact(1, this.poll);
			this.echoing = got.length === 1 && got[0] === 0x52;
			if (got.length === 1 && got[0] === ACK) return this.identify();
			if (got.length && !other) {
				other = true;
				this.log(`something answers that is not the update mode (${hexs(got)}); listening on`);
			}
			since = this.echoing ? since || Date.now() : 0;
			const tell = !!since && Date.now() - since >= this.echoAfter;
			if (tell !== told) this.onEcho(told = tell);
			if (this.echoing) await sleep(Math.min(100, this.poll));	// an echo comes at once: don't flood the line
		}
		throw Object.assign(new BfError("the radio did not report update mode"), { code: "no-update-mode" });
	}

	// Is the loader on the cable now? Steps 1-3 for a short time; null when nothing answers as the loader does. A loader
	// found waits for step 4 from this instance
	async probe(timeout = 1500) {
		try {
			return await this.listen(timeout);
		} catch (e) {
			if (e instanceof BfError && e.code === "no-update-mode") return null;
			throw e;
		}
	}

	// Steps 4-9: the erase, every block, the end. onPage(i, total); onPhase("erase" | "write", {run, runs}: which of the
	// writes this is). An error at a block has tries: the writes that ended at one. The loader acknowledges
	// each block by its CRC; there is no checksum over the whole image to compare. Returns the blocks written.
	async write(raw, { name = "rfoundry.bin", onPage = () => {}, onPhase = () => {}, signal } = {}) {
		checkImage(raw, this.appMax);
		try {	// step 7 erases the whole application area, whatever the image's size
			protect.check(this.protect, "progmem", this.appStart, this.appStart + this.appMax, "let the loader erase");
		} catch (e) {
			throw new BfError(e.message);
		}
		if (signal?.aborted) throw new BfError("stopped");
		if (!this.ready) await this.hello();
		this.ready = false;
		this.failed = null;	// the first block that ended a transfer: what the page reports if no later run completes
		this.log(`   bootloader found (${text(this.id)})`);
		await this.exchange(4, [0x45, 0, 0, 0, 0], [ACK]);
		// tries counts the writes a block ended; one the radio restarted before (power lost) says nothing of the cable
		for (let run = 1, tries = 0; ; run++) {
			try {
				return await this.transfer(raw, { name, onPage, onPhase, signal, run });
			} catch (e) {
				if (Number.isInteger(e.block) && !e.restarted) tries++;
				if (!Number.isInteger(e.block) || run >= this.runs) throw Number.isInteger(e.block) ? Object.assign(e, { tries }) : e;
				this.log(`   ${e.why}: starting the write again from the erase (${run} of ${this.runs - 1})`);
				await this.settle();
				await this.s.write(Uint8Array.of(ABORT));	// ends a transfer that is still open; the loader ignores it otherwise
				await this.settle();
			}
		}
	}

	// Steps 5-9. run: past 1, the transfer before this one failed. The loader takes a new one from step 5, without a power
	// cycle, unless the radio has restarted
	async transfer(raw, { name, onPage, onPhase, signal, run }) {
		if (signal?.aborted) throw new BfError("stopped");
		const total = blocksNeeded(raw.length);
		try {
			await this.exchange(5, [START], [CRC_REQ]);
			await this.exchange(6, [SOH], [CRC_REQ]);
			onPhase("erase", { run, runs: this.runs });
			const blk = headerBlock(name, raw.length);
			const crc = xmodem(blk);
			this.log("   step 7: header sent, the radio erases the application area (up to about 15 s) ...");
			const t0 = Date.now();
			await this.exchange(7, [0x00, 0xFF, ...blk, crc >> 8, crc & 0xFF], [ACK, CRC_REQ], { timeout: this.eraseTimeout, what: " (erase)" });
			this.log(`   erased in ${((Date.now() - t0) / 1000).toFixed(1)} s`);
		} catch (e) {
			throw run > 1 && e instanceof BfError ? Object.assign(this.lost(this.failed.n, `${this.failed.why}, then ${e.message}`), { restarted: true }) : e;
		}
		onPhase("write", { run, runs: this.runs });
		for (let i = 0; i < total; i++) {
			if (signal?.aborted) throw new BfError("stopped");
			await this.sendBlock((i + 1) & 0xFF, raw.subarray(i * BLOCK, (i + 1) * BLOCK));
			onPage(i + 1, total);
		}
		await this.s.write(Uint8Array.of(EOT));
		await this.readExact(1, 500);	// the radio may answer before it restarts; not required
		this.log("   done");
		return total;
	}

	// A block that ended the transfer. block: the page counts these per cable, since one that loses a block keeps losing
	// them (iapui.js)
	lost(n, why) {
		this.failed ||= { n, why };
		return Object.assign(new BfError(`step 8, block ${n}: ${why}. The application area is erased now: the radio won't start until an installation completes. Enter update mode again and repeat it`), { block: n, why: `block ${n}: ${why}` });
	}

	// One block. A damaged one is refused with 18, and the loader ends the transfer. A repeat of a block the loader has
	// already ends the transfer too, without an answer. While the transfer is open the loader answers 43 to any byte,
	// so no 43 to 02 means that it is over
	async sendBlock(n, chunk) {
		const frame = dataFrame(n, chunk);
		let last = null;
		for (let attempt = 0; attempt < 1 + this.retries; attempt++) {
			if (attempt) {
				this.log(`   block ${n}: ${last}, sending it again (${attempt} of ${this.retries})`);
				await this.settle();	// the loader may still wait for the rest of the block
			}
			await this.s.write(Uint8Array.of(STX));
			let got = await this.readExact(1, this.stepTimeout);
			if (!(got.length === 1 && got[0] === CRC_REQ)) throw this.lost(n, `answered ${hexs(got)} to 02 instead of 43`);
			await this.s.write(frame);
			got = await this.readExact(1, this.stepTimeout);
			if (got.length === 1 && got[0] === ACK) return;
			last = got[0] === CAN ? "refused (18)" : `answered ${hexs(got)}`;
			if (got[0] === CAN) throw this.lost(n, last);
		}
		throw this.lost(n, `${last} after ${1 + this.retries} tries`);
	}
}
