// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A radio for the tests of the editor's fast codeplug link: the firmware's own engine (tests/host/cpsSim) with a chip
// UID, on a line where any request or reply can be lost, damaged or held back, and the port can go away at any moment.

import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawn } from "node:child_process";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { frame, parseFrames } from "../static/js/flasher/link.js";
import { concat } from "../static/js/flasher/bytes.js";
import { CodeplugImage, CODEPLUG_SPAN } from "../static/js/codeplug/image.js";
import { encode, empty, newChannel } from "../static/js/codeplug/model.js";
import { CpsSerial, writeRanges, VFOS } from "../static/js/codeplug/transport.js";

const FX = JSON.parse(readFileSync(join(process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests", "codeplug.json"), "utf8"));
export const RADIOS = [{ id: "sim", codeplug: { base: 0, end: 0xE00000, names: ["sim"] } }];
export const OP = { INFO: 0, SUMS: 1, READ: 2, BEGIN: 3, BLOCK: 4, DATA: 5, END: 6, COMMIT: 7, STATUS: 8, ABORT: 9 };
export const FAST = 0x1C;
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// The fast protocol's operation in a request, null for any other
export const opOf = (d) => (d[0] === 0xA5 && d[2] === FAST ? d[6] : null);

const sims = new Set();
process.on("exit", () => { for (const s of [...sims]) s.close(); });

export class Radio {
	// uid: the byte its chip UID is filled with, null for a radio that doesn't say
	constructor({ image = null, uid = 0x11, staging = true } = {}) {
		Object.assign(this, { uid, ops: [], pending: new Map(), rest: new Uint8Array(0), sinks: new Set(), reply: null });
		this.dir = mkdtempSync(join(tmpdir(), "rfoundry-fs-"));
		const args = ["--dump", join(this.dir, "dump.bin")];
		if (!staging) args.push("--no-staging");
		if (image) {
			writeFileSync(join(this.dir, "image.bin"), image.bytes);
			args.push("--image", join(this.dir, "image.bin"));
		}
		this.p = spawn(FX.cpssim, args, { stdio: ["pipe", "pipe", "ignore"] });
		this.p.stdin.on("error", () => {});
		this.p.stdout.on("data", (b) => this.out(new Uint8Array(b)));
		// never what keeps a test file running: a failed test ends, and the simulator with it
		this.p.unref();
		for (const x of this.p.stdio) x?.unref?.();
		sims.add(this);
	}

	// Its replies one frame at a time, the ones cpsSim has no answer for filled in. reply(frame, op, radio) returns
	// what goes on the line instead: bytes, or null for nothing
	out(b) {
		this.rest = concat(this.rest, b);
		if (this.rest[0] !== 0xA5) {
			this.emit(this.rest);
			this.rest = new Uint8Array(0);
			return;
		}
		for (let f; (f = parseFrames(this.rest)[0]);) {
			this.rest = this.rest.slice(f.end);
			let p = f.payload;
			if (f.cmd === 0x8B) p = this.uid === null ? Uint8Array.of(1) : Uint8Array.of(0, ...new Uint8Array(28).fill(this.uid));
			if (f.cmd === 0x8F) p = Uint8Array.of(0, 1, 0, ...new Uint8Array(24));
			const op = f.cmd === (FAST | 0x80) ? this.pending.get(f.seq) : null;
			const whole = frame(f.cmd, f.seq, p);
			const sent = this.reply ? this.reply(whole, op, this) : whole;
			if (sent) this.emit(sent);
		}
	}

	emit(b) { for (const s of this.sinks) s(b); }

	take(d) {
		for (const f of parseFrames(d)) {
			if (f.cmd !== FAST) continue;
			this.ops.push(f.payload[0]);
			this.pending.set(f.seq, f.payload[0]);
		}
		this.p.stdin.write(d);
	}

	count(op) { return this.ops.filter((x) => x === op).length; }

	// Its flash as it is once everything sent was done
	async flash() {
		this.p.ref();
		const done = new Promise((r) => this.p.on("close", r));
		this.p.stdin.end();
		await done;
		const b = new Uint8Array(readFileSync(join(this.dir, "dump.bin")));
		this.close();
		return b;
	}

	close() {
		this.sinks.clear();
		this.p.kill("SIGKILL");
		rmSync(this.dir, { recursive: true, force: true });
		sims.delete(this);
	}
}

// A port. on: the radio at its other end. request(bytes, op, port) runs ahead of every request: "drop" loses it
export class Port {
	constructor(on, request = null) {
		Object.assign(this, { on: null, request, lost: false, buf: new Uint8Array(0) });
		this.sink = (b) => { this.buf = concat(this.buf, b); };
		this.plug(on);
	}
	plug(radio) {
		this.on?.sinks.delete(this.sink);
		this.on = radio;
		radio?.sinks.add(this.sink);
	}
	// The device goes away, as a USB radio's does
	unplug() {
		this.plug(null);
		this.lost = true;
	}
	clear() { this.buf = new Uint8Array(0); }
	take(n) {
		const o = this.buf.slice(0, n);
		this.buf = this.buf.slice(n);
		return o;
	}
	async write(d) {
		d = Uint8Array.from(d);
		if (this.lost) throw new DOMException("The device has been lost.", "NetworkError");
		if (this.request?.(d, opOf(d), this) === "drop") return;
		this.on?.take(d);
	}
	async close() { this.plug(null); }
}

export function transport(port, { timeout = 400, waiting } = {}) {
	const tr = new CpsSerial(port, { waiting });
	tr.link.timeout = timeout;
	return tr;
}

// What the page does on a connection: which radio, read, write, verify. {tr, have}
export async function program(port, want, { iddb = false, timeout, waiting, before = () => {} } = {}) {
	const tr = transport(port, { timeout, waiting });
	await tr.who(RADIOS);
	const have = await tr.read({ iddb: false });
	before(tr);
	const r = await tr.write(want, have, { iddb });
	await tr.verify(want, r.plan);
	await tr.finish();
	return { tr, have };
}

// A codeplug: n channels named after tag
export function codeplug(tag, n = 60) {
	const m = empty();
	Object.assign(m.general, { radioName: "Q0TEST", dmrId: 9990001 });
	for (let i = 1; i <= n; i++) m.channels.push(newChannel({ name: `${tag} ${i}`, rxHz: 446000000 + i * 12500, txHz: 446000000 + i * 12500 }));
	return encode(m);
}

// The first address of the codeplug where a radio's flash isn't want's (the live VFOs left out), or -1
export function differs(flash, want, ranges = writeRanges()) {
	const w = CodeplugImage.from(want.bytes.slice(0, CODEPLUG_SPAN)).bytes;
	for (const [a, b] of ranges)
		for (let i = a; i < b; i++) if (flash[i] !== w[i] && !(i >= VFOS[0] && i < VFOS[1])) return i;
	return -1;
}
