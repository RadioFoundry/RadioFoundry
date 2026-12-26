// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Two radios on ports the browser already knows: the page asks which one, and takes a port by itself only when a single
// radio answers (link.js knownRadioPort, used by the codeplug editor, the installer and the support page).

import assert from "node:assert/strict";
import { test } from "node:test";
import { knownRadioPort, parseFrames, frame, limits, CABLES, RFOUNDRY_USB } from "../static/js/flasher/link.js";

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// A granted USB port with a radio on it: uid, the byte its chip UID is filled with (null: firmware that doesn't say);
// board null: nothing answers. cable: a programming cable, which gets the send check. opening: how long open() takes
class Port {
	constructor(board, uid = null, { cable = false, opening = 0, stalled = false } = {}) {
		Object.assign(this, { board, uid, cable, opening, stalled, isOpen: false, opens: 0 });
	}
	getInfo() { return { ...(this.cable ? CABLES[0] : RFOUNDRY_USB) }; }
	async open() {
		if (this.opening) await sleep(this.opening);
		if (this.isOpen) throw new DOMException("The port is already open.", "InvalidStateError");
		this.isOpen = true;
		this.opens++;
		this.readable = new ReadableStream({ start: (c) => { this.out = c; } });
		this.writable = new WritableStream({ write: (d) => (this.stalled ? new Promise(() => {}) : this.answer(d)) });
	}
	async close() {
		if (this.readable.locked) throw new TypeError("Cannot cancel a locked stream");
		this.isOpen = false;
	}
	answer(d) {
		for (const f of this.board === null ? [] : parseFrames(d)) {
			const say = (...b) => this.out.enqueue(frame(f.cmd | 0x80, f.seq, Uint8Array.from(b)));
			if (f.cmd === 0x02) say(0, ...new TextEncoder().encode(`proto=1\ngit=0123abcd\nboard=${this.board}\nfeatures=FM\n`));
			else if (this.uid === null) say(1);
			else say(0, ...new Uint8Array(28).fill(this.uid));
		}
	}
}

async function known(t, ports, want) {
	const was = Object.getOwnPropertyDescriptor(globalThis, "navigator");
	t.after(() => (was ? Object.defineProperty(globalThis, "navigator", was) : delete globalThis.navigator));
	Object.defineProperty(globalThis, "navigator", { configurable: true, value: { serial: { getPorts: async () => ports } } });
	const r = await knownRadioPort([RFOUNDRY_USB, ...CABLES], want);
	t.after(() => r?.stream.close());
	return r;
}
const open = (ports) => ports.map((p) => p.isOpen);

test("two radios answer: neither is taken, and both ports are closed for the chooser to hand out", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A", 0x11), new Port("A", 0x22)];
	assert.equal(await known(t, ports), null);
	assert.deepEqual(open(ports), [false, false]);
});

test("two radios that don't give a chip UID can't be told apart: the page asks", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A"), new Port("A")];
	assert.equal(await known(t, ports), null);
	assert.deepEqual(open(ports), [false, false]);
});

test("one radio on two ports, its USB and its programming cable, is one radio: no question", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A", 0x11), new Port("A", 0x11, { cable: true })];
	assert.equal((await known(t, ports))?.port, ports[0]);
	assert.deepEqual(open(ports), [true, false]);
});

test("one radio and a port where nothing answers, in either order: the radio is taken", { timeout: 20000 }, async (t) => {
	for (const at of [0, 1]) {
		const radio = new Port("A", 0x11), ports = [new Port(null)];
		ports.splice(at, 0, radio);
		const r = await known(t, ports);
		assert.equal(r?.port, radio);
		assert.equal(r.probe.board, "A");
		assert.deepEqual(open(ports), ports.map((p) => p === radio));
	}
});

test("two radios, one of them the kind looked for: that one is taken", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A", 0x11), new Port("B", 0x22)];
	assert.equal((await known(t, ports, (p) => p.board === "B"))?.port, ports[1]);
	assert.deepEqual(open(ports), [false, true]);
});

// --- Ports that are no radio, or a slow one, beside a radio that answered ---

for (const [what, other] of [["a cable with nothing on it", { cable: true }], ["a cable that takes no data", { cable: true, stalled: true }],
	["a port that takes 4 s to open", { opening: 4000 }]]) {
	test(`a radio and ${what}: the radio is taken in time for the click`, { timeout: 20000 }, async (t) => {
		const ports = [new Port("A", 0x11), new Port(null, null, other), new Port(null, null, other)], start = Date.now();
		assert.equal((await known(t, ports))?.port, ports[0]);
		assert.ok(Date.now() - start < limits.others + 1000, `${Date.now() - start} ms`);
	});
}

test("a port that opens after the page stopped waiting is closed again, and the radio's port isn't", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A", 0x11), new Port("A", 0x22, { opening: 2500 })];
	assert.equal((await known(t, ports))?.port, ports[0]);
	assert.equal(ports[1].opens, 0, "not open yet");
	for (let n = 0; n < 60 && !(ports[1].opens && !ports[1].isOpen); n++) await sleep(100);
	assert.equal(ports[1].opens, 1);
	assert.deepEqual(open(ports), [true, false]);
});

test("a second radio that isn't of the kind looked for: the first is taken", async (t) => {
	const ports = [new Port("A", 0x11), new Port("B", 0x22)];
	assert.equal((await known(t, ports, (p) => p.board === "A"))?.port, ports[0]);
	assert.deepEqual(open(ports), [true, false]);
});

test("a second radio behind a cable that takes no data is still seen", { timeout: 20000 }, async (t) => {
	const ports = [new Port("A", 0x11), new Port(null, null, { cable: true, stalled: true }), new Port("A", 0x22, { cable: true })];
	assert.equal(await known(t, ports), null);
	assert.deepEqual([ports[0].isOpen, ports[2].isOpen], [false, false]);
});
