// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The cable radio pages (c7000ui.js) against a small stand-in for the DOM: a check the user left (Start over, Back)
// draws nothing into the step that replaced it. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

// ---- just enough DOM for dom.js h() and the radio picture
class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.dataset = {};
		this.style = {};
		this.isConnected = false;
	}
	append(...cs) { for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) }); }
	showModal() {}
	close() {}
	remove() { document.body.children = document.body.children.filter((c) => c !== this); }
	appendChild(c) { this.append(c); return c; }
	replaceChildren(...cs) { this.children = []; this.append(...cs); }
	setAttribute(k, v) { this.attrs[k] = v; }
	getAttribute(k) { return this.attrs[k] ?? null; }
	setAttributeNS(ns, k, v) { this.attrs[k] = v; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	click() { if (!this.disabled) for (const f of this.listeners.click || []) f({ preventDefault() {} }); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	get firstChild() { return this.children[0]; }
	// ".class" only
	querySelector(sel) {
		for (const c of this.children) {
			if (!(c instanceof El)) continue;
			if (String(c.className || c.attrs.class || "").split(" ").includes(sel.slice(1))) return c;
			const deeper = c.querySelector(sel);
			if (deeper) return deeper;
		}
		return null;
	}
}
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), createElementNS: (ns, t) => new El(t), body: new El("body"),
	getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };

const c7ui = await import("../static/js/flasher/c7000ui.js");
const c7 = await import("../static/js/flasher/c7000.js");

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const fb = json("flash-boards.json");
const radio = json("radios.json").radios.find((r) => fb.c7000.boards[r.id]);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

test("install done: a check still running when the user starts over draws nothing and calls no nav bar", async () => {
	assert.ok(radio, "an HR_C7000 radio in radios.json");
	const forwards = [];
	const state = { radio, task: "install", fakeC7: {}, forward: (b) => forwards.push(b), data: { fb } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {} });
	// no cable left: the check ends at once with no answer, as after a radio that stays silent
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, resetAt: Date.now() - 5000 };
	const box = c7ui.doneView();
	box.isConnected = true;
	// Start over: a new session and the next step's nav bar
	const after = [];
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null };
	state.forward = (b) => after.push(b);
	await sleep(100);
	assert.equal(after.length, 0, "nothing put in the nav bar of the step that replaced it");
	assert.ok(forwards.length >= 1);
});

// The radio stays in its update mode after the write until the user switches it off and on: the page must not say that it
// restarted before anything was heard from it
test("update mode install done: the page keeps asking for the off and on until it hears the radio", async () => {
	const limits = { ...c7ui.doneLimits };
	Object.assign(c7ui.doneLimits, { cycle: 50, heard: 50, reopen: 20 });
	// a cable: what comes back for each request (null: nothing)
	const cable = (answer) => ({ buf: new Uint8Array(0), received: 0, lineErrors: 0, sent: 0, answer,
		clear() { this.buf = new Uint8Array(0); }, take(n) { const out = this.buf.slice(0, n); this.buf = this.buf.slice(n); return out; }, async close() {},
		async write(d) { this.sent++; const b = this.answer?.(d); if (b) { this.buf = b; this.received += b.length; } } });
	const r = json("radios.json").radios.find((x) => x.flash.update_mode === "iap");
	const what_off = r.kind === "mobile" ? /disconnect the radio's power cable for a few seconds/ : /take the battery out for a few seconds/;
	const run = (stream) => {
		const state = { radio: r, task: "install", fakeC7: { iap: {}, stream }, forwards: [], data: { fb } };
		state.forward = (b) => state.forwards.push(b);
		c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {} });
		state.c7 = { log: { add() {}, el: new El("div") }, how: "iap", stream, resetAt: Date.now() - 60000 };
		const box = c7ui.doneView();
		box.isConnected = true;
		return { box, state, buttons: () => state.forwards.filter(Boolean).map((b) => b.textContent) };
	};
	const asks = ({ box, buttons }, what) => {
		assert.match(box.textContent, /Turn the radio off and on again/, what);
		assert.match(box.textContent, what_off, what);
		assert.doesNotMatch(box.textContent, /has restarted/, what);
		assert.deepEqual(buttons(), [], what);
	};
	try {
		// silent, well past the wait; then a radio that is heard but gives no answer
		const quiet = cable(null), a = run(quiet);
		await sleep(2300);
		asks(a, "nothing heard");
		assert.ok(quiet.sent >= 2, "still listening");
		quiet.answer = () => Uint8Array.of(0x00, 0x80);
		for (let i = 0; i < 60 && !a.buttons().length; i++) await sleep(100);
		assert.match(a.box.textContent, /has restarted but does not respond/);
		assert.deepEqual(a.buttons(), ["Check Again"]);
		// a cable that sends the request back: no radio in that
		const b = run(cable((d) => d.slice()));
		await sleep(2300);
		asks(b, "the page's own data");
		b.state.c7 = null;
		// the cable pulled out: opened again once it is back, the page stays usable meanwhile
		const gone = Object.assign(cable(null), { lost: true }), back = cable(null), d = run(gone);
		await sleep(100);
		asks(d, "cable out");
		assert.equal(gone.sent, 0);
		d.state.fakeC7.stream = back;
		await sleep(1300);
		assert.ok(back.sent >= 1, "the cable is used again");
		asks(d, "cable back");
		d.state.c7 = null;
	} finally {
		Object.assign(c7ui.doneLimits, limits);
	}
});

test("restore: a backup without the program memory (the calibration or the data memory alone) says so, offers no restore", () => {
	const forwards = [];
	let reset = 0;
	const parts = new Map([["c7000-calibration", { what: "c7000-calibration", file: "calibration.bin", complete: true, addr: 0, data: new Uint8Array(16) }]]);
	const state = { radio, task: "restore", forward: (b) => forwards.push(b), data: { fb },
		bundle: { meta: { radio: { name: radio.name }, created: new Date().toISOString(), firmware_now: { kind: "stock" } }, parts } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() { reset++; } });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null };
	const box = c7ui.restoreView();
	assert.match(box.textContent, /no program memory/);
	// what to do instead, in the notice and as the step's one action: no Restore button
	assert.match(box.textContent, /manufacturer firmware file instead of this backup/);
	assert.equal(forwards.length, 1);
	assert.match(forwards[0].textContent, /Select a Firmware File/);
	forwards[0].click();
	assert.equal(reset, 1);
});

test("install: a write without a codec warns above the button; the write logs its range and that the bootloader is unchanged", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	if (!("classList" in El.prototype)) Object.defineProperty(El.prototype, "classList", { get() { return { add() {}, remove() {} }; } });
	const C = fb.c7000;
	const forwards = [];
	const state = { radio, task: "install", forward: (b) => forwards.push(b), data: { fb }, fakeC7: {},
		firmware: { image: Uint8Array.from({ length: 8192 }, (_, i) => (i * 7 + 1) & 0xFF), source: "test", manifest: { version: "t" } } };
	const diag = await import("../static/js/diag.js");
	diag.reset();
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished() {}, flashMark() {},
		errorText: (e) => e.message, next() {} });
	const boot = new Uint8Array(C.app_start).fill(0xA5);
	let bootNow = boot;
	const writes = [];
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, decision: { mode: "none" }, analysis: { notRead: true },
		stub: { attach: async () => true, dump: async () => bootNow.slice(), ledSequence: async () => {}, resetChip: async () => {}, mayBeIncomplete: () => false,
			writeProgram: async (data, start, { onSector }) => {
				for (const a of [C.app_start, C.app_start + 4096]) { onSector(a, "todo"); onSector(a, "written"); writes.push(a); }
				return { written: 2, same: 0 };
			} } };
	const box = c7ui.writeView();
	// the warning says why: nothing backed up, no stock file; and that the codec can be added by installing again
	assert.match(box.textContent, /will not include the DMR voice codec/i);
	assert.match(box.textContent, /was not backed up and no supported manufacturer.s firmware file was selected/);
	assert.doesNotMatch(box.textContent, /no way back/i);
	// Install asks once more (nocodec.js): Escape stays, Go Back returns to the check step, Install Anyway writes
	const dialogs = () => document.body.children.filter((c) => c.tagName === "DIALOG");
	const pick = (label) => {
		const find = (el) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c) : null)).find(Boolean));
		find(dialogs()[0]).listeners.click[0]({ preventDefault() {} });
	};
	forwards.at(-1).click();
	await sleep(0);
	assert.equal(dialogs().length, 1);
	assert.match(dialogs()[0].textContent, /Install Without DMR Voice\?.*not be able to send or receive DMR voice calls/);
	dialogs()[0].listeners.cancel[0]({ preventDefault() {} });
	await sleep(0);
	assert.equal(dialogs().length, 0);
	assert.equal(writes.length, 0, "nothing written when the dialog is dismissed");
	let rendered = 0;
	state.step = 4;
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished() {}, flashMark() {},
		errorText: (e) => e.message, next() {}, render() { rendered++; } });
	forwards.at(-1).click();
	await sleep(0);
	state.c7none = true;
	pick("Go Back and Add the Codec");
	await sleep(0);
	assert.equal(state.step, 3, "back to the check step");
	assert.equal(state.c7none, false, "the file picker shows again there");
	assert.equal(rendered, 1);
	assert.equal(writes.length, 0);
	forwards.at(-1).click();
	await sleep(0);
	pick("Install Anyway");
	await sleep(1500);
	assert.match(diag.trail(50).join("\n"), /no codec confirm \{"answer":"go"\}/);
	const tr = diag.trail(50).join("\n");
	assert.match(tr, /write range/);
	assert.match(tr, new RegExp(`"first":"0x${C.app_start.toString(16).toUpperCase().padStart(8, "0")}"`));
	assert.match(tr, /"bootloader":"unchanged"/);
	// a bootloader area that differs after the write is an error, not an install that finished
	diag.reset();
	bootNow = boot;
	state.c7.stub.writeProgram = async (data, start, { onSector }) => { bootNow = new Uint8Array(C.app_start).fill(0); onSector(C.app_start, "written"); return { written: 1, same: 0 }; };
	const box2 = c7ui.writeView();
	forwards.at(-1).click();
	await sleep(0);
	pick("Install Anyway");
	await sleep(300);
	assert.match(box2.textContent, /bootloader area changed/);
	assert.match(diag.trail(50).join("\n"), /"bootloader":"changed"/);
});

test("install: a verified install whose restart read fails is done, not a failed install", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	if (!("classList" in El.prototype)) Object.defineProperty(El.prototype, "classList", { get() { return { add() {}, remove() {} }; } });
	const C = fb.c7000;
	const forwards = [], finished = [];
	const state = { radio, task: "install", forward: (b) => forwards.push(b), data: { fb }, fakeC7: {},
		firmware: { image: Uint8Array.from({ length: 8192 }, (_, i) => (i * 7 + 1) & 0xFF), source: "test", manifest: { version: "t" } } };
	let nexts = 0;
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished: (s, e) => finished.push(e),
		flashMark() {}, errorText: (e) => e.message, next() { nexts++; } });
	const boot = new Uint8Array(C.app_start).fill(0xA5);
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, decision: { mode: "none" }, analysis: { notRead: true },
		stub: { attach: async () => true, dump: async () => boot.slice(), ledSequence: async () => {}, mayBeIncomplete: () => false, resetSent: false,
			restartFirmware: async () => { throw new Error("no clean reply"); },
			writeProgram: async (data, start, { onSector }) => { onSector(C.app_start, "written"); return { written: 1, same: 0 }; } } };
	const box = c7ui.writeView();
	const dialogs = () => document.body.children.filter((c) => c.tagName === "DIALOG");
	const find = (el, label) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c, label) : null)).find(Boolean));
	forwards.at(-1).click();
	await sleep(0);
	find(dialogs().at(-1), "Install Anyway").listeners.click[0]({ preventDefault() {} });
	await sleep(1800);
	assert.deepEqual(finished, [undefined], "recorded as a finished install");
	assert.match(box.textContent, /verified, but the radio did not restart/);
	assert.doesNotMatch(box.textContent, /Do Not Turn|failed/i);
	assert.equal(forwards.at(-1).textContent, "Continue");
	forwards.at(-1).click();
	assert.equal(nexts, 1);
});

test("backup: unticking the program memory says such a backup can't restore the radio's firmware", () => {
	const state = { radio, task: "backup", forward() {}, data: { fb } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, noteReadout() {} });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, size: {}, stopSizing: true,
		stub: { size: {}, sums: async () => { throw new Error("no radio"); } } };
	const box = c7ui.backupView();
	const all = (el) => [el, ...(el.children || []).filter((c) => c instanceof El).flatMap(all)];
	const note = all(box).find((e) => /initial radio firmware/.test(e.textContent) && e.className?.includes?.("notice"));
	assert.ok(note, "the note is on the page");
	assert.equal(note.hidden, true, "hidden while the program memory is ticked");
	const progmem = all(box).find((e) => e.tagName === "INPUT" && e.attrs.type === "checkbox");
	progmem.checked = false;
	for (const f of progmem.listeners.change) f({ target: progmem });
	assert.equal(note.hidden, false, "shown once it is unticked");
});

test("led_hints false: the steps describe no LED, on the radio's own chip or its second", () => {
	const quiet = json("radios.json").radios.filter((r) => fb.c7000.boards[r.flash.board] && r.flash.led_hints === false);
	for (const r of quiet) {
		const s = r.flash.second;
		assert.ok(!s || s.led_hints === false, `${r.id}: its second SoC follows the radio`);
		// as app.js secondRadio() makes it
		const chips = [r, ...(s ? [{ ...r, id: s.board, second_of: r.id, flash: { ...s, via: r.flash.board } }] : [])];
		for (const radio of chips) {
			const state = { radio, task: "install", forward() {}, data: { fb } };
			c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {} });
			state.c7 = { log: { add() {}, el: new El("div") }, stream: null };
			const box = c7ui.connectView();
			const lamps = (e) => (e instanceof El ? (e.className === "rt-lamp" ? 1 : 0) + e.children.reduce((n, c) => n + lamps(c), 0) : 0);
			assert.equal(lamps(box), 0, `${radio.id}: no LED drawn on the radio's picture`);
			assert.doesNotMatch(box.textContent, /\bLEDs?\b|blink/i, `${radio.id}: ${box.textContent}`);
		}
	}
});

test("backup: a backup made through an untried stock build offers its program memory read with a report", async (t) => {
	// what the run touches of the browser: the leave warning and the backup's download
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	globalThis.location ??= { origin: "http://test" };
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	El.prototype.remove ??= function () {};
	t.after(() => { URL.createObjectURL = made; });
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb, site: { git: "test" } } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, noteReadout: async () => {},
		flashStarted: () => 0, flashFinished() {}, errorText: (e) => e.message });
	const progmem = new Uint8Array(fb.c7000.progmem_size).fill(0xFF);
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, size: {}, stopSizing: true, stockUntried: { version: "909E.DBB.EARSAB.018" },
		stub: { size: {}, sums: async () => { throw new Error("no radio"); }, dump: async () => progmem.slice(), ledSequence: async () => {} } };
	const box = c7ui.backupView();
	const all = (el) => [el, ...(el.children || []).filter((c) => c instanceof El).flatMap(all)];
	// the program memory only: the other parts need a radio
	for (const cb of all(box).filter((e) => e.tagName === "INPUT" && e.attrs.type === "checkbox").slice(1)) {
		cb.checked = false;
		for (const f of cb.listeners.change || []) f({ target: cb });
	}
	forwards.at(-1).click();
	for (let i = 0; i < 100 && !state.stockRead; i++) await sleep(20);
	assert.equal(state.stockRead?.name, `program-memory-${radio.id}-909E.DBB.EARSAB.018.bin`);
	assert.match(box.textContent, /send the program memory read/);
});

test("backup: a connection lost after the step was drawn goes back to the connect step, which says why", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const forwards = [];
	const started = [];
	let rendered = 0;
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb, site: { git: "test" } } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, noteReadout: async () => {}, render: () => rendered++,
		flashStarted: (u) => started.push(u), flashFinished() {}, errorText: (e) => e.message });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, size: {}, stopSizing: true,
		stub: { size: {}, sums: async () => { throw new Error("no radio"); } } };
	c7ui.backupView();
	state.c7.stub = null;	// the device lost while the page waited (the blank count fails, the session drops the stub)
	forwards.at(-1).click();
	for (let i = 0; i < 50 && !rendered; i++) await sleep(10);
	assert.equal(rendered, 1, "the step is drawn again");
	assert.equal(started.length, 0, "no backup is started on a loader that is gone");
	const box = c7ui.backupView();
	assert.match(box.textContent, /stopped answering on the cable/);
	assert.match(box.textContent, /Choose Cable/);
});

// Field (Sentry OPENDIGITALRADIO-M): the cable's reading stopped (the device lost, or the reading gave up) while the
// session kept its loader; the backup step then asked it for every request seven times and failed "no reply header"
test("backup: a cable whose reading stopped is chosen again, not asked seven times per request", async () => {
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	let closed = 0, asked = 0;
	state.c7 = { log: { add() {}, el: new El("div") }, size: {}, stopSizing: true,
		stream: { lost: true, close: async () => { closed++; } }, stub: { size: {}, attach: async () => { asked++; return null; } } };
	const box = c7ui.backupView();
	assert.match(box.textContent, /stopped answering on the cable/);
	assert.equal(state.c7.stub, null, "the session dropped the loader");
	assert.equal(state.c7.stream, null, "and the cable");
	await sleep(0);
	assert.equal(closed, 1, "the port is closed so it can be opened again");
	assert.equal(asked, 0, "nothing was sent to it");
});

test("backup: a failed read whose loader no longer answers sends Try Again to the connect step", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const forwards = [];
	const finished = [];
	let rendered = 0;
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb, site: { git: "test" } } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, noteReadout: async () => {}, render: () => rendered++,
		flashStarted: () => 0, flashFinished: (s, e) => finished.push(e), errorText: (e) => e.message });
	let dumps = 0;
	state.c7 = { log: { add() {}, el: new El("div") }, stream: { lost: false, close: async () => {} }, size: {}, stopSizing: true,
		stub: { size: {}, sums: async () => { throw new Error("no radio"); },
			dump: async () => { dumps++; throw new Error("op 0x5: no clean reply after 7 tries (no or malformed reply header)"); },
			mayBeIncomplete: () => false, attach: async () => null } };	// the radio was switched off: HELLO goes unanswered
	const box = c7ui.backupView();
	forwards.at(-1).click();
	for (let i = 0; i < 50 && !finished.length; i++) await sleep(10);
	await sleep(10);
	assert.match(box.textContent, /no clean reply/);
	assert.equal(state.c7.stub, null, "the dead loader is dropped");
	forwards.at(-1).click();
	for (let i = 0; i < 50 && !rendered; i++) await sleep(10);
	assert.equal(rendered, 1, "Try Again draws the step again: the connect step");
	assert.equal(dumps, 1, "the dead loader was not asked again");
});

// Field (Sentry OPENDIGITALRADIO-1F): Back from the check step while it read; the connect step's stub check ran on the
// same cable at once, and both failed on each other's frames
test("install: Back from a check that reads stops the read before the connect step asks the stub", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const forwards = [];
	const state = { radio, task: "install", forward: (b) => forwards.push(b), data: { fb, site: { git: "test" } } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, noteReadout: async () => {}, errorText: (e) => e.message });
	const order = [];
	let signal = null;
	state.c7 = { log: { add() {}, el: new El("div") }, stream: { lost: false, close: async () => {} }, how: "rom",
		stub: { size: {}, sums: async () => { throw new Error("no count"); },
			dump: (mem, a, b, opts) => new Promise((ok, fail) => {
				signal = opts.signal;
				order.push("read");
				opts.signal.addEventListener("abort", () => setTimeout(() => { order.push("read stopped"); fail(new Error("stopped")); }, 30));
			}),
			drain: async () => {},
			attach: async () => { order.push("attach"); return null; } } };
	c7ui.checkView();
	forwards.at(-1).click();
	for (let i = 0; i < 50 && !signal; i++) await sleep(10);
	assert.ok(signal, "the read runs");
	c7ui.connectView();
	for (let i = 0; i < 50 && !order.includes("attach"); i++) await sleep(10);
	assert.ok(signal.aborted, "leaving the check step stops its read");
	assert.deepEqual(order, ["read", "read stopped", "attach"], "the stub is asked only once the read has ended");
});

test("backup: Start over while the blank sectors are counted: the late count draws nothing and throws nothing", async (t) => {
	const thrown = [];
	const catcher = (e) => thrown.push(e);
	process.on("unhandledRejection", catcher);
	t.after(() => process.off("unhandledRejection", catcher));
	let lose;
	const state = { radio, task: "backup", forward() {}, data: { fb } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, noteReadout() {} });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, size: {},
		stub: { size: {}, sums: () => new Promise((_, no) => { lose = () => no(new Error("The device has been lost.")); }) } };
	c7ui.backupView();
	assert.ok(lose, "the count is under way");
	// what reset() leaves (OPENDIGITALRADIO-39): no radio, no cable session
	state.radio = null;
	delete state.c7;
	lose();
	await sleep(50);
	assert.deepEqual(thrown.map(String), []);
});

test("restore: the write logs its range and that the bootloader is unchanged, as an install does", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const C = fb.c7000;
	const forwards = [];
	const pm = new Uint8Array(C.progmem_size).fill(0xFF);
	pm.fill(0x11, C.app_start, C.app_start + 8192);
	const slot0 = C.boards[radio.flash.board].slot[0];
	pm.fill(0x22, slot0, slot0 + 3 * C.sector);
	const state = { radio, task: "restore", forward: (b) => forwards.push(b), data: { fb },
		bundle: { meta: { radio: { name: radio.name }, firmware_now: { kind: "stock" } },
			parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: "program-memory.bin", complete: true, addr: 0, data: pm }]]) } };
	const diag = await import("../static/js/diag.js");
	diag.reset();
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished() {}, flashMark() {},
		errorText: (e) => e.message });
	const boot = new Uint8Array(C.app_start).fill(0xA5);
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null,
		stub: { dump: async () => boot.slice(), ledSequence: async () => {}, resetChip: async () => {}, restartFirmware: async () => {},
			writeProgram: async (data, start, { onSector }) => {
				onSector(C.app_start, "todo");
				onSector(C.app_start, "written");
				for (let a = slot0; a < slot0 + 3 * C.sector; a += C.sector) onSector(a, "same");
				return { written: 1, same: 3 };
			} } };
	state.fakeC7 = {};
	const box = c7ui.restoreView();
	forwards.at(-1).click();
	for (let i = 0; i < 300 && !/Restore complete/.test(box.textContent); i++) await sleep(10);
	assert.match(box.textContent, /Restore complete/);
	// what was not written is said in words: a codec the radio already had as the backup has it looked skipped
	assert.match(box.textContent, /Parts written: 1\. Parts that already matched the backup and were not written again: 3\./);
	assert.match(box.textContent, /codec in the radio already matched the backup/);
	const tr = diag.trail(50).join("\n");
	assert.match(tr, /restore bundle \{"progmem":true/);
	assert.match(tr, /write range \{"sectors":1,.*"bootloader":"unchanged"/);
});

test("progress bar: a stall says how long it has waited; an error shown ends the shimmer and the wait line", async (t) => {
	const { progressBar, notice } = await import("../static/js/flasher/dom.js");
	const now = Date.now;
	t.after(() => { Date.now = now; });
	const p = progressBar();
	p.el.isConnected = true;
	p.set(3, 10, "Program Memory");
	const [track, , wait] = p.el.children;
	assert.equal(track.className, "progress active");
	Date.now = () => now() + 6000;	// nothing new for six seconds
	await sleep(1100);
	assert.equal(wait.hidden, false);
	assert.match(wait.textContent, /Still waiting for the radio \(\d+ s\)/);
	notice("the radio no longer responds", "bad");	// the step failed with the bar at 30%
	assert.equal(track.className, "progress");
	assert.equal(wait.hidden, true);
	await sleep(1100);
	assert.equal(wait.hidden, true, "no wait line after the failure");
});

test("spinner: hidden from screen readers; a redraw starts at the angle the last one reached", async (t) => {
	const { spinner } = await import("../static/js/flasher/dom.js");
	const now = Date.now;
	t.after(() => { Date.now = now; });
	Date.now = () => 7200 * 1000 + 300;
	const s = spinner();
	assert.equal(s.className, "spinner");
	assert.equal(s.attrs["aria-hidden"], "true");
	assert.equal(s.attrs.style, "animation-delay: -300ms");
	globalThis.matchMedia = (q) => ({ matches: q.includes("reduce") });	// reduced motion: the 2.4 s turn in site.css
	t.after(() => { delete globalThis.matchMedia; });
	Date.now = () => 7200 * 1000 + 2000;
	assert.equal(spinner().attrs.style, "animation-delay: -2000ms");
});

test("beta notice: once per session and again after 12 hours; storage that throws shows it again rather than failing", async () => {
	const { showBetaNotice, BETA_NOTICE_EVERY_MS } = await import("../static/js/flasher/beta.js");
	const make = () => {
		const dlg = new El("dialog");
		dlg.open = false;
		dlg.showModal = () => { dlg.open = true; };
		dlg.close = () => { dlg.open = false; for (const f of dlg.listeners.close || []) f(); };
		return { dlg, doc: { getElementById: (id) => (id === "beta-notice" ? dlg : null) } };
	};
	const kept = new Map();
	const store = () => ({ getItem: (k) => kept.get(k) ?? null, setItem: (k, v) => kept.set(k, v) });
	let t = 1_000_000;
	const now = () => t;
	const a = make();
	assert.equal(showBetaNotice(a.doc, store, now), true);
	assert.equal(a.dlg.open, true);
	a.dlg.close();
	t += BETA_NOTICE_EVERY_MS - 1;
	const b = make();
	assert.equal(showBetaNotice(b.doc, store, now), false, "dismissed: not shown again within 12 hours");
	assert.equal(b.dlg.open, false);
	t += 1;
	const d = make();
	assert.equal(showBetaNotice(d.doc, store, now), true, "12 hours after it was closed: shown again");
	d.dlg.close();
	assert.equal(kept.get("rfoundry.betaNoticeSeen"), String(t), "the new close restarts the 12 hours");
	kept.set("rfoundry.betaNoticeSeen", "1");
	assert.equal(showBetaNotice(make().doc, store, now), true, "an old flag value counts as long ago");
	const c = make();
	assert.equal(showBetaNotice(c.doc, () => { throw new Error("SecurityError"); }), true);
	c.dlg.close();	// closing without storage doesn't throw
	assert.equal(showBetaNotice({ getElementById: () => null }, store), false, "a page without the notice");
});

// ---- leaving loader mode (#352, #353), against the simulated radio

const { FakeC7000, c7000Simulation } = await import("../static/js/flasher/fakec7000.js");
const { Stub, stubImages, CABLE_UARTS } = await import("../static/js/flasher/stub.js");
const stubImage = stubImages(json("c7000-stub.json"));

// A radio whose loader runs already, as after a backup interrupted by a cable pull or a closed tab
async function loaderRunning(t, state) {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const sim = await c7000Simulation(fb.c7000, radio.id, 7000, radio);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), dataSize: 0x200000, speed: 200, romWindow: 50, bootTime: 50, board: sim.board, codecId: sim.codecId });
	t.after(() => r.stop());
	setTimeout(() => r.powerOn(), 20);
	const s = new Stub(r.stream, { log() {} });
	await s.waitForRom(5000);
	await s.loadThroughRom(stubImage.image, stubImage.load);
	assert.equal(r.state, "stub");
	state.fakeC7 = r;
	state.c7 = { log: { add() {}, el: new El("div") }, stream: r.stream };
	return r;
}
const all = (el) => [el, ...(el.children || []).filter((c) => c instanceof El).flatMap(all)];

test("restart task: a radio left in loader mode is reset and the page ends on a finished screen", async (t) => {
	const forwards = [];
	const state = { radio, task: "restart", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	const r = await loaderRunning(t, state);
	const box = c7ui.restartView();
	box.isConnected = true;
	for (let i = 0; i < 300 && !/restarted into normal mode/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /restarted into normal mode/);
	assert.ok(r.events.includes("reset"), "the chip was reset");
	assert.equal(state.c7.stream, null, "the session let go of the cable");
	assert.equal(forwards.at(-1).textContent, "Finish");
});

test("connect step: a loader already running offers Restart Radio next to Continue and goes nowhere by itself", async (t) => {
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	let went = 0;
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message, next: () => went++ });
	const r = await loaderRunning(t, state);
	const box = c7ui.connectView();
	box.isConnected = true;
	for (let i = 0; i < 300 && !(buttons(forwards).includes("Continue") && forwards.at(-1).length === 2); i++) await sleep(20);
	const [restart, cont] = forwards.at(-1);
	assert.equal(restart.textContent, "Restart Radio");
	assert.equal(cont.textContent, "Continue");
	await sleep(1700);
	assert.equal(went, 0, "the step does not go on without the user");
	assert.ok(!r.events.includes("reset"));
	restart.click();
	assert.equal(forwards.at(-1), null, "the actions go at once: no second reset, no Continue into a radio restarting");
	for (let i = 0; i < 300 && !/restarted into normal mode/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /restarted into normal mode/);
	assert.doesNotMatch(box.textContent, /Receiver B/);
	assert.equal(r.events.filter((e) => e === "reset").length, 1);
	assert.equal(went, 0);
});

test("connect step: Restart Radio whose state read fails offers Try Again and Install, without the no-firmware notice", async (t) => {
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message, next() {} });
	const r = await loaderRunning(t, state);
	const box = c7ui.connectView();
	box.isConnected = true;
	for (let i = 0; i < 300 && !(buttons(forwards).includes("Continue") && forwards.at(-1).length === 2); i++) await sleep(20);
	const [restart] = forwards.at(-1);
	state.c7.stub.spi = async () => { throw new Error("no clean reply"); };	// a loader nothing erased through
	restart.click();
	for (let i = 0; i < 100 && !buttons(forwards).includes("Continue"); i++) await sleep(20);
	assert.deepEqual(forwards.at(-1).map((b) => b.textContent), ["Try Again", "Install"], "the click is no wrong-radio flag");
	assert.match(box.textContent, /can always be connected again/);
	assert.doesNotMatch(box.textContent, /Do Not Turn/, "no erase of ours: not 'no complete firmware'");
	assert.ok(!r.events.includes("reset"));
});

test("install: a read whose codec isn't mapped is offered for mapping on every radio the page reads, once per read; a RadioFoundry one never", async () => {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const C = fb.c7000;
	for (const board of Object.keys(C.boards)) for (const mark of [null, "RadioFoundry"]) {
		const r = { ...radio, id: board, flash: { ...radio.flash, board } };
		const offers = [], forwards = [];
		const state = { radio: r, task: "install", forward: (b) => forwards.push(b), data: { fb, radios: [r] }, c7want: { progmem: true, cal: false, q128: false } };
		c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, next() {}, noteReadout: async () => {}, flashStarted: () => 0,
			flashFinished() {}, flashMark() {}, errorText: (e) => e.message, analysisOffer: (cand, id) => { offers.push([cand, id]); return new El("div"); } });
		const progmem = new Uint8Array(c7.totalSize(C, board)).fill(0xFF);
		for (let i = C.app_start; i < C.app_start + 8192; i++) progmem[i] = (i * 7) & 0xFF;
		if (mark) progmem.set(new TextEncoder().encode("RadioFoundry"), C.app_start + 0x400);
		if (C.boards[board].bootloader_id) progmem.set(new TextEncoder().encode(C.boards[board].bootloader_id), 0x100);
		state.c7 = { log: { add() {}, el: new El("div") }, stream: null, size: {}, stopSizing: true, progmem, analysis: await c7.analyze(progmem, C, board) };
		assert.equal(state.c7.analysis.firmware, mark ? "rfoundry" : "unknown", board);
		const first = c7ui.mapOffer(state.c7);
		assert.equal(c7ui.mapOffer(state.c7), first, "a redraw keeps what it says");
		assert.equal(offers.length, mark ? 0 : 1, board);
		if (mark) continue;
		assert.equal(offers[0][0].file.data, progmem, "sent whole");
		assert.equal(offers[0][0].reason, "progmem-dump");
		assert.equal(offers[0][1], board);
	}
});

test("backup: after Restart Radio the task ends on a finished screen, not at the connect step again", async (t) => {
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	El.prototype.remove ??= function () {};
	t.after(() => { URL.createObjectURL = made; });
	globalThis.location ??= { origin: "http://test" };
	const forwards = [], offers = [];
	let rendered = 0;
	const state = { radio, task: "backup", step: 1, forward: (b) => forwards.push(b), data: { fb, site: { git: "test" } }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render: () => rendered++, noteReadout: async () => {}, errorText: (e) => e.message,
		flashStarted: () => 0, flashFinished() {}, analysisOffer: (cand, board) => { offers.push([cand, board]); return new El("div"); } });
	const r = await loaderRunning(t, state);
	const stub = new Stub(r.stream, { log() {} });
	assert.ok(await stub.attach());
	Object.assign(state.c7, { stub, how: "attach" });
	const box = c7ui.backupView();
	// the program memory only keeps the run short
	for (const cb of all(box).filter((e) => e.tagName === "INPUT" && e.attrs.type === "checkbox").slice(1)) {
		cb.checked = false;
		for (const f of cb.listeners.change || []) f({ target: cb });
	}
	forwards.at(-1).click();
	for (let i = 0; i < 500 && !/Backup saved/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /Backup saved/);
	// the firmware it read gives no codec: offered for mapping here, as read from the radio
	assert.equal(offers.length, 1);
	assert.equal(offers[0][0].reason, "progmem-dump");
	assert.equal(offers[0][0].file.data, state.c7.progmem);
	assert.match(offers[0][0].note, /^read by the page/);
	assert.equal(offers[0][1], radio.flash.board);
	const leave = forwards.at(-1);
	assert.equal(leave.textContent, "Restart Radio");
	leave.click();
	assert.ok(leave.disabled, "one reset: a second click does nothing");
	for (let i = 0; i < 500 && !rendered; i++) await sleep(20);	// the loader is asked whether it is gone
	assert.equal(rendered, 1);
	assert.ok(r.events.includes("reset"));
	const after = c7ui.backupView();
	assert.match(after.textContent, /Backup saved as/);
	assert.match(after.textContent, /back in normal mode/);
	assert.doesNotMatch(after.textContent, /Choose Cable/);
	// the simulated radio runs its original firmware: Update has nothing to update
	assert.deepEqual(forwards.at(-1).map((b) => b.textContent), ["Install", "Finish"]);
	// another radio picked meanwhile (Back, then the radio step) starts its own backup at the connect step
	const other = { ...radio, id: `${radio.id}-other` };
	state.radio = other;
	assert.match(c7ui.backupView().textContent, /Connect Your/);
	state.radio = radio;
	c7ui.backupView();
	// a cable still open is closed first, or the next task finds its port already open
	let closed = 0;
	const fake = state.fakeC7;
	delete state.fakeC7;
	state.c7.stream = { close: async () => { closed++; } };
	forwards.at(-1)[0].click();
	await sleep(20);
	state.fakeC7 = fake;
	assert.equal(closed, 1);
	assert.equal(state.task, "install");
	assert.equal(state.step, 0);
	assert.equal(state.c7, null, "the install starts with a new session: its check step reads the radio itself");
	assert.equal(state.backupDone, undefined, "nothing tells the next task its backup is done");
});

// A radio with a second chip (flash.second): the write step installs both, one after the other (c7000ui.js S.chain)
const twoChip = json("radios.json").radios.find((r) => r.flash.second && fb.c7000.boards[r.id]);
const installImage = (r, seed) => {
	const img = Uint8Array.from({ length: 8192 }, (_, i) => (i * seed + 1) & 0xFF);
	const fs = r.flash.bl2;
	if (fs) {	// an install image: the BL2's signature, then RadioFoundry's reset handler (iap.js checkInstallImage)
		img.set(fs.head.match(/../g).map((x) => parseInt(x, 16)), 0);
		img.set([0x80, 0xC0, 0x20, 0x70], fs.size);
	}
	return img;
};
function twoChipHost({ second = true } = {}) {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	if (!("classList" in El.prototype)) Object.defineProperty(El.prototype, "classList", { get() { return { add() {}, remove() {} }; } });
	const C = fb.c7000;
	const forwards = [], calls = { next: 0, render: 0, exit: 0, writes: [], resets: [] };
	const other = { ...twoChip, id: twoChip.flash.second.board, second_of: twoChip.id, flash: { ...twoChip.flash.second, via: twoChip.flash.board } };
	const state = { radio: twoChip, task: "install", step: 4, forward: (b) => forwards.push(b), data: { fb, radios: [twoChip] }, fakeC7: {},
		firmware: { image: installImage(twoChip, 7), source: "radio image", manifest: { version: "t" },
			second: second ? { image: installImage(other, 11), source: "second image", manifest: { version: "t" } } : null } };
	const stub = (id = state.radio.id) => ({ attach: async () => true, dump: async () => new Uint8Array(C.app_start).fill(0xA5), ledSequence: async () => {},
		resetChip: async () => { calls.resets.push(id); }, restartFirmware: async () => { calls.resets.push(id); }, mayBeIncomplete: () => false, passExit: async () => { calls.exit++; return true; },
		writeProgram: async (data, start, { onSector }) => {
			onSector(C.app_start, "todo");
			onSector(C.app_start, "written");
			calls.writes.push(state.radio.id);
			return { written: 1, same: 0 };
		} });
	const session = () => ({ log: { add() {}, el: new El("div") }, stream: null, decision: { mode: "keep" }, analysis: {}, stub: stub() });
	state.c7 = session();
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished() {}, flashMark() {},
		errorText: (e) => e.message, next() { calls.next++; }, render() { calls.render++; }, stepName: () => state.stepName || "write",
		// as app.js toSecond()
		toSecond() {
			if (!state.firmware.second) return false;
			state.first = { radio: state.radio, firmware: state.firmware };
			state.radio = other;
			state.firmware = state.firmware.second;
			return true;
		} });
	return { state, forwards, calls, other, session };
}

test("a radio with a second chip: one Install writes the radio's chip and goes on in the same step, the second chip's write starts by itself", async () => {
	assert.ok(twoChip, "a radio with flash.second in radios.json");
	const { state, forwards, calls, other, session } = twoChipHost();
	const { allBackends } = await import("../static/js/flasher/backends.js");
	const backend = allBackends().find((b) => b.id === "c7000-stub");
	const box = c7ui.writeView();
	assert.doesNotMatch(box.textContent, /takes two firmware images/, "no separate narration: one card of both parts");
	assert.match(box.textContent, /^InstallThis radio installs in two parts\..*Receiver A radio image.*Receiver B second image/);
	assert.equal(state.chain.stage, "write");
	assert.ok(!backend.noBack("write"), "Back still leads to the radio's own steps before its write");
	forwards.at(-1).click();
	for (let i = 0; i < 200 && !calls.render; i++) await sleep(20);
	assert.deepEqual(calls.writes, [twoChip.id]);
	assert.equal(state.chain.stage, "connect", "on to the second chip, still in the write step");
	assert.equal(state.radio.id, other.id);
	assert.deepEqual(calls.resets, [], "the radio's chip doesn't restart: its loader passes the cable to the second chip");
	assert.ok(state.c7.main, "the radio chip's loader goes with the second chip's session");
	assert.equal(calls.next, 0, "no step of its own in between");
	assert.ok(backend.noBack("write"), "no Back into the first chip's steps once it is written");
	// the second chip's loader answers through the first (the connect stage, not run here): its write needs no click
	state.c7 = { ...session(), main: state.c7.main, passing: true };
	state.chain.stage = "write2";
	const shown = forwards.length;
	const part = c7ui.writeView();
	assert.match(part.textContent, /^Install.*Receiver A Written\. Receiver A restarts after receiver B is installed\..*Receiver B.*Installing/);
	for (let i = 0; i < 200 && !calls.next; i++) await sleep(20);
	assert.deepEqual(calls.writes, [twoChip.id, other.id], "written without a click");
	assert.ok(forwards.slice(shown).every((b) => !b || !b.listeners || b.disabled !== undefined), "its Install button was never needed");
	assert.equal(calls.exit, 1, "the radio chip's loader takes the cable back");
	assert.deepEqual(calls.resets, [other.id, twoChip.id], "the second chip restarts, then the first");
	assert.equal(calls.next, 1, "on to the done step");
	assert.equal(state.chain.stage, "done");
	assert.ok(backend.noBack("done"));
});

// Field: the second chip's part asked again for the backup the user had just chosen for the radio's chip
test("a radio with a second chip: the second chip's backup follows the radio chip's choices, without its data memory", async () => {
	const { state, forwards, calls, session } = twoChipHost();
	state.c7want = { progmem: true, cal: true, q128: true };	// everything, for the radio's own chip
	c7ui.writeView();
	forwards.at(-1).click();
	for (let i = 0; i < 200 && !calls.render; i++) await sleep(20);
	assert.equal(state.chain.stage, "connect");
	assert.deepEqual(state.chain.want, { progmem: true, cal: true, q128: false });
	assert.equal(state.c7want, null);
	// the second chip's check stage: it reads at once, as chosen, with nothing to pick
	const dumps = [];
	state.chain.stage = "check";
	state.c7 = { ...session(), main: state.c7.main, analysis: null, decision: null };
	state.c7.stub.dump = async (mem, a, b) => { dumps.push(mem); return new Uint8Array(b - a).fill(0xA5); };
	state.c7.stub.sums = async () => ({});
	const box = c7ui.checkView();
	assert.doesNotMatch(box?.textContent || "", /Stock File|only copy/i, "no way to skip and no only-copy warning again");
	for (let i = 0; i < 100 && !dumps.length; i++) await sleep(10);
	assert.equal(dumps[0], "progmem", "the program memory is read without a click");
	assert.ok(!dumps.includes("nand") && !dumps.includes("q128"), "the second chip's data memory is not read");
	assert.equal(state.c7want.q128, false);
});

test("a radio with a second chip and no image for it: the radio's chip alone, as on any radio", async () => {
	const { state, forwards, calls } = twoChipHost({ second: false });
	state.c7.stream = { close() {} };
	Object.assign(state.c7.stub, { committed: async () => true, passTo: async () => {}, secondRuns: async () => true, passExit: async () => true });
	const box = c7ui.writeView();
	assert.doesNotMatch(box.textContent, /Receiver B/);
	assert.equal(state.chain, null);
	forwards.at(-1).click();
	for (let i = 0; i < 200 && !calls.next; i++) await sleep(20);
	assert.equal(calls.next, 1);
	assert.equal(calls.render, 0);
});

test("the second chip's stages: the steps' own ways back stay within them", async () => {
	const { state, calls } = twoChipHost();
	c7ui.writeView();
	// a write that lost its loader goes two steps back: from the second chip's write, to its connect stage
	state.chain.stage = "write2";
	state.c7.decision = { mode: "keep" };
	state.c7.stub.writeProgram = async () => { throw new Error("cable"); };
	state.c7.stub.attach = async () => false;
	state.radio = { ...twoChip, id: twoChip.flash.second.board, second_of: twoChip.id, flash: { ...twoChip.flash.second, via: twoChip.flash.board } };
	state.first = { radio: twoChip, firmware: state.firmware };
	state.firmware = state.firmware.second;
	const forwards = [];
	state.forward = (b) => forwards.push(b);
	c7ui.writeView();
	for (let i = 0; i < 200 && !/again/i.test(forwards.at(-1)?.textContent || ""); i++) await sleep(20);
	forwards.at(-1).click();
	for (let i = 0; i < 200 && !calls.render; i++) await sleep(20);
	assert.equal(state.chain.stage, "connect");
	assert.equal(state.step, 4, "the page stays on the write step");
});

// A cable session as the connect step finds it when the task already opened the cable: nothing answers on it
function deadCable(state, stream) {
	state.c7 = { log: { add() {}, el: new El("div") }, stream };
	delete state.fakeC7;
}

// Field: a low-quality cable left the connect step at "Searching for the radio" for good
test("connect step: a cable that keeps sending data nobody asked for is named, with the way on", async (t) => {
	const { limits } = await import("../static/js/flasher/stub.js");
	const was = limits.drain;
	limits.drain = 200;
	const stream = { buf: new Uint8Array(0), clear() { this.buf = new Uint8Array(0); }, take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write() {}, async close() {} };
	const noise = setInterval(() => { stream.buf = Uint8Array.of(...stream.buf.slice(-64), 0x00); }, 5);
	t.after(() => { limits.drain = was; clearInterval(noise); });
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	assert.match(box.textContent, /Searching for the radio/);
	for (let i = 0; i < 400 && !/Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /keeps delivering data that nothing asked for \(\d+ bytes in \d+ s\)/);
	assert.match(box.textContent, /Unplug the cable from the computer/);
	const [anyway, again] = forwards.at(-1);
	assert.equal(anyway.textContent, "Continue Anyway");
	assert.equal(again.textContent, "Try Again");
	assert.equal(state.c7.stream, stream, "the cable is kept for Continue Anyway");
	anyway.click();
	for (let i = 0; i < 400 && /Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.doesNotMatch(box.textContent, /Cable Problem Detected/, "the search goes on to the next way in");
});

test("connect step: a cable that left the computer's USB is said as that, not as a radio that doesn't answer", async () => {
	let closed = 0;
	const stream = { buf: new Uint8Array(0), lost: true, clear() {}, take() { return new Uint8Array(0); },
		async write() { throw Object.assign(new Error("The device has been lost."), { name: "NetworkError" }); }, async close() { closed++; } };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	// the cable goes while the step searches (one already gone when the step is drawn is asked for again at once)
	deadCable(state, { ...stream, lost: false });
	const box = c7ui.connectView();
	box.isConnected = true;
	Object.assign(state.c7.stream, { lost: true, write: stream.write, close: stream.close });
	for (let i = 0; i < 400 && !/Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /disconnected from the computer while the page was using it/);
	assert.equal(state.c7.stream, null, "the session forgot the cable");
	assert.equal(closed, 1);
	assert.equal(forwards.at(-1).textContent, "Try Again");
});

// Field: a Prolific cable on a Mac stopped sending after a port close, and the page went on to listen for the boot ROM
// through it. The send check as the cable opens finds it: the step names the fault, says to replug it and, if it comes
// back, to use a better cable, and offers Try Again
test("connect step: a cable that takes no data is found as it opens, with what to do and Try Again", async (t) => {
	const { limits } = await import("../static/js/flasher/link.js");
	const was = { ...limits };
	Object.assign(limits, { sendCheck: 50 });
	const nav = Object.getOwnPropertyDescriptor(globalThis, "navigator");
	t.after(() => { Object.assign(limits, was); nav ? Object.defineProperty(globalThis, "navigator", nav) : delete globalThis.navigator; });
	let taken = 0;
	const dead = { isOpen: false, getInfo: () => ({ usbVendorId: 0x067B, usbProductId: 0x2303 }),
		async open() { this.isOpen = true; this.readable = null; this.writable = { getWriter: () => ({
			write: () => (taken++ < 3 ? Promise.resolve() : new Promise(() => {})), async abort() {}, releaseLock() {} }) }; },
		async close() { this.isOpen = false; } };
	Object.defineProperty(globalThis, "navigator", { value: { serial: { getPorts: async () => [dead], requestPort: async () => dead } }, configurable: true });
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	delete state.fakeC7;
	state.c7 = null;
	const box = c7ui.connectView();
	box.isConnected = true;
	const choose = [forwards.at(-1)].flat().find((b) => b?.textContent === "Choose Cable");
	assert.ok(choose, `the cable step: ${[forwards.at(-1)].flat().map((b) => b?.textContent)}`);
	choose.click();
	for (let i = 0; i < 300 && !/Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /stopped taking data from the computer/);
	assert.match(box.textContent, /Unplug the cable from the computer/);
	assert.match(box.textContent, /FTDI chip/);
	assert.equal(dead.isOpen, false, "closed again, for Try Again");
	assert.equal([forwards.at(-1)].flat().filter(Boolean).at(-1).textContent, "Try Again");
});

// Field: a cable that held the radio's line low. The boot ROM's greeting came through, the radio heard nothing, and
// the page went on to load the stub into a radio that had started its firmware
test("connect step: a radio that is heard and hears nothing is said as a cable that only carries data one way", async () => {
	const sent = [];
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write(b) { sent.push(b); }, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	// nothing answers: the step asks for the radio to be switched off, then listens while it is switched on
	const press = async (label) => {
		for (let i = 0; i < 500; i++) {
			const b = [forwards.at(-1)].flat().find((x) => x?.textContent === label);
			if (b) return b.click();
			await sleep(20);
		}
		assert.fail(`no ${label} button: ${box.textContent.slice(0, 200)}`);
	};
	await press("Radio Is Off");
	const answer = (b) => b.length === 4 && b[0] === 0x02 && b[1] === 0x14 && b[2] === 0x00 && b[3] === 0x03;
	for (let i = 0; i < 200 && !sent.some(answer); i++) await sleep(10);
	assert.ok(sent.some(answer), "the answers go out ahead of the greeting");
	say(0x00, 0x02, 0x24, 0x00, 0x03);
	await sleep(80);
	say(0x00, 0xC0, 0x00, 0x03);		// the ROM stops waiting and names the application it starts
	for (let i = 0; i < 300 && !/Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /radio received none of this page's answers and started normally/);
	assert.match(box.textContent, /hold the radio's PTT line/);
	assert.equal(state.c7.stream, null, "the session forgot the cable");
	assert.equal([forwards.at(-1)].flat().filter(Boolean).at(-1).textContent, "Try Again");
});

// Field: the wait for the boot ROM started on a session a cable fault had left without a cable, failed on the missing
// one, and the install went on without it
test("connect step: with the cable dropped, the boot ROM wait asks for the cable again", async () => {
	const stream = { buf: new Uint8Array(0), clear() {}, take() { return new Uint8Array(0); }, async write() {}, async close() {} };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	const button = (label) => [forwards.at(-1)].flat().find((x) => x?.textContent === label);
	for (let i = 0; i < 500 && !button("Radio Is Off"); i++) await sleep(20);
	state.c7.stream = null;
	button("Radio Is Off").click();
	await sleep(20);
	assert.ok(button("Choose Cable"), "the cable step again");
	assert.match(box.textContent, /stopped answering on the cable/);
});

// Field (#1802): a radio switched off greeted on power it drew through a CH340 cable and restarted at the first block.
// The page said the radio responded, with nothing left on screen telling the user to switch it on
test("connect step: a radio that restarts at the first block leaves the instruction to switch it on on screen and listens on", async () => {
	const sent = [];
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write(b) { sent.push(b); }, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message,
		stubJson: async () => json("c7000-stub.json") });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	const press = async (label) => {
		for (let i = 0; i < 500; i++) {
			const b = [forwards.at(-1)].flat().find((x) => x?.textContent === label);
			if (b) return b.click();
			await sleep(20);
		}
		assert.fail(`no ${label} button: ${box.textContent.slice(0, 200)}`);
	};
	await press("Radio Is Off");
	const answer = (b) => b.length === 4 && b[0] === 0x02 && b[1] === 0x14;
	for (let i = 0; i < 200 && !sent.some(answer); i++) await sleep(10);
	const block = (b) => b.length > 64 && b[0] === 0x02 && b[1] === 0x18;
	say(0x02, 0x24, 0x00, 0x03);
	for (let round = 0; round < 3; round++) {
		const from = sent.length;
		for (let i = 0; i < 300 && !sent.slice(from).some(block); i++) await sleep(10);
		assert.ok(sent.slice(from).some(block), `block 0 sent (round ${round})`);
		assert.match(box.textContent, /Turn the radio on/, "the instruction stays until the ROM takes a block");
		assert.doesNotMatch(box.textContent, /The radio responded/);
		// the ROM starts again instead of acknowledging; the page answers that greeting and loads again
		say(0x02, 0x24, 0x00, 0x03);
		for (let i = 0; i < 200 && !/restarted before this page could prepare/.test(box.textContent); i++) await sleep(10);
		assert.match(box.textContent, /restarted before this page could prepare/);
		assert.match(box.textContent, /Turn the radio on/);
	}
	assert.doesNotMatch(box.textContent, /Preparing the radio failed/);
	[forwards.at(-1)].flat().find((x) => x?.textContent === "Cancel")?.click();
});

// The listening step keeps its Cancel until the ROM takes a block: a click on it during the load ends the load too
test("connect step: Cancel while the first block is on its way stays cancelled when the ROM acknowledges it", async () => {
	const sent = [];
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write(b) { sent.push(b); }, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message,
		stubJson: async () => json("c7000-stub.json") });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	const shown = (label) => [forwards.at(-1)].flat().find((x) => x?.textContent === label);
	for (let i = 0; i < 500 && !shown("Radio Is Off"); i++) await sleep(20);
	shown("Radio Is Off").click();
	for (let i = 0; i < 200 && !sent.some((b) => b.length === 4 && b[1] === 0x14); i++) await sleep(10);
	const blocks = () => sent.filter((b) => b.length > 64 && b[1] === 0x18).length;
	say(0x02, 0x24, 0x00, 0x03);
	for (let i = 0; i < 300 && !blocks(); i++) await sleep(10);
	assert.equal(blocks(), 1);
	shown("Cancel").click();
	const cable = box.textContent;
	assert.doesNotMatch(cable, /Turn the radio on/);
	say(0x02, 0x05, 0x00, 0x03);
	await sleep(200);
	assert.equal(box.textContent, cable, "the cable step stays");
	assert.equal(blocks(), 1, "no block after the click");
});

// A radio that restarts at every load (switched on, or on cable power for good) ends in a message that names the
// restarts, with Try Again, instead of listening on
test("connect step: a radio that keeps restarting at the first block ends in a message that says so", async (t) => {
	const was = c7ui.connectLimits.restartWait;
	c7ui.connectLimits.restartWait = 600;
	t.after(() => { c7ui.connectLimits.restartWait = was; });
	const sent = [];
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write(b) { sent.push(b); if (b.length > 64 && b[1] === 0x18) setTimeout(() => say(0x02, 0x24, 0x00, 0x03), 5); }, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message,
		stubJson: async () => json("c7000-stub.json") });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	for (let i = 0; i < 500 && ![forwards.at(-1)].flat().some((x) => x?.textContent === "Radio Is Off"); i++) await sleep(20);
	[forwards.at(-1)].flat().find((x) => x?.textContent === "Radio Is Off").click();
	for (let i = 0; i < 200 && !sent.some((b) => b.length === 4 && b[1] === 0x14); i++) await sleep(10);
	say(0x02, 0x24, 0x00, 0x03);
	for (let i = 0; i < 400 && !/restarted every time/.test(box.textContent); i++) await sleep(10);
	assert.match(box.textContent, /restarted every time this page began to prepare the radio/);
	assert.ok(sent.filter((b) => b.length > 64 && b[1] === 0x18).length >= 2, "loaded again after a restart");
	assert.ok([forwards.at(-1)].flat().some((x) => x?.textContent === "Try Again"));
});

test("connect step: a radio that restarts once and then only greets and gives up ends in the same message", async (t) => {
	const was = c7ui.connectLimits.restartWait;
	c7ui.connectLimits.restartWait = 600;
	t.after(() => { c7ui.connectLimits.restartWait = was; });
	const sent = [];
	let loads = 0, timer = null;
	t.after(() => clearInterval(timer));
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write(b) { sent.push(b); if (b.length > 64 && b[1] === 0x18 && !loads++) { cycle(); timer = setInterval(cycle, 250); } }, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	// no answer is taken after the first restart: the greeting, and the sign-off 48 ms later
	const cycle = () => { say(0x02, 0x24, 0x00, 0x03); setTimeout(() => say(0x00, 0x10, 0x00, 0x03), 48); };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message,
		stubJson: async () => json("c7000-stub.json") });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	for (let i = 0; i < 500 && ![forwards.at(-1)].flat().some((x) => x?.textContent === "Radio Is Off"); i++) await sleep(20);
	[forwards.at(-1)].flat().find((x) => x?.textContent === "Radio Is Off").click();
	for (let i = 0; i < 200 && !sent.some((b) => b.length === 4 && b[1] === 0x14); i++) await sleep(10);
	say(0x02, 0x24, 0x00, 0x03);
	for (let i = 0; i < 400 && !/restarted every time/.test(box.textContent); i++) await sleep(10);
	assert.match(box.textContent, /restarted every time this page began to prepare the radio/);
	assert.doesNotMatch(box.textContent, /Cable Problem Detected/);
	assert.ok([forwards.at(-1)].flat().some((x) => x?.textContent === "Try Again"));
});

// Field: a PL2303 adapter in a bad state read the line at another rate; the page listened on for its full 3 minutes
test("connect step: the radio's greeting read at the wrong rate is said as a cable fault at once, with Try Again", async () => {
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() { this.buf = new Uint8Array(0); },
		take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
		async write() {}, async close() {} };
	const say = (...b) => { stream.buf = Uint8Array.of(...stream.buf, ...b); stream.received += b.length; };
	const forwards = [];
	const state = { radio, task: "backup", forward: (b) => forwards.push(b), data: { fb }, board: fb.boards[radio.flash.board] };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
	deadCable(state, stream);
	const box = c7ui.connectView();
	box.isConnected = true;
	const press = async (label) => {
		for (let i = 0; i < 500; i++) {
			const b = [forwards.at(-1)].flat().find((x) => x?.textContent === label);
			if (b) return b.click();
			await sleep(20);
		}
		assert.fail(`no ${label} button: ${box.textContent.slice(0, 200)}`);
	};
	await press("Radio Is Off");
	await sleep(100);
	say(0x70, 0x80, 0x70, 0x00, 0x7C);
	await sleep(55);
	say(0x00, 0x00, 0x00, 0x7C);
	for (let i = 0; i < 100 && !/Cable Problem Detected/.test(box.textContent); i++) await sleep(20);
	assert.match(box.textContent, /never the radio's greeting/);
	assert.match(box.textContent, /9 bytes, 0 line errors/);
	assert.match(box.textContent, /FTDI chip/);
	assert.equal(state.c7.stream, null, "the session forgot the cable");
	assert.equal([forwards.at(-1)].flat().filter(Boolean).at(-1).textContent, "Try Again");
});

// The page needs the DOM, so its restart path is checked in its source: a loader found left running says nothing about
// the flash (read from the radio instead), no restart reaches a radio whose application's start sector reads blank or
// can't be read, and a refused restart offers Try Again or Install, never Continue, and nothing on a wrong radio
// The restore view with a stand-in loader: stub fields override the defaults
async function restoreWith(stub) {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	if (!("classList" in El.prototype)) Object.defineProperty(El.prototype, "classList", { get() { return { add() {}, remove() {} }; } });
	const C = fb.c7000;
	const forwards = [], finished = [];
	const pm = new Uint8Array(C.progmem_size).fill(0xFF);
	pm.fill(0x11, C.app_start, C.app_start + 8192);
	const state = { radio, task: "restore", forward: (b) => forwards.push(b), data: { fb }, fakeC7: {},
		bundle: { meta: { radio: { name: radio.name }, firmware_now: { kind: "stock" } },
			parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: "program-memory.bin", complete: true, addr: 0, data: pm }]]) } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, flashStarted: () => 0, flashFinished: (s, e) => finished.push(e),
		flashMark() {}, errorText: (e) => e.message });
	const boot = new Uint8Array(C.app_start).fill(0xA5);
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null,
		stub: { dump: async () => boot.slice(), ledSequence: async () => {}, resetChip: async () => {}, restartFirmware: async () => {},
			attach: async () => true, mayBeIncomplete: () => false, resetSent: false, reconnect: async () => {},
			writeProgram: async (data, start, { onSector }) => { onSector(C.app_start, "written"); return { written: 1, same: 0 }; }, ...stub } };
	const box = c7ui.restoreView();
	forwards.at(-1).click();
	for (let i = 0; i < 300 && !/verified|Do Not Turn|failed|retry|again/i.test(box.textContent); i++) await sleep(10);
	await sleep(1500);
	return { box, finished, state };
}

test("restore: a stop past the first erase carries on through the same loader, as an install does", async () => {
	const C = fb.c7000;
	let runs = 0;
	const stub = { mayBeIncomplete() { return this.touched; }, touched: false };
	stub.writeProgram = async function (data, start, { onSector }) {
		runs++;
		this.touched = this.runWrote = true;
		if (runs === 1) throw new DOMException("the device has been lost", "NetworkError");
		this.touched = false;
		onSector(C.app_start, "written");
		return { written: 1, same: 0 };
	};
	const { box, finished } = await restoreWith(stub);
	assert.equal(runs, 2, "the restore ran again after the reconnect");
	assert.deepEqual(finished, [undefined]);
	assert.match(box.textContent, /Restore complete/);
});

test("restore: a failure that leaves the radio maybe incomplete says not to switch the radio off, never the retry help", async () => {
	const { box, finished } = await restoreWith({ mayBeIncomplete: () => true,
		writeProgram: async () => { throw new Error("verify after write: sectors differ at 0xc000"); } });
	assert.equal(finished.length, 1);
	assert.ok(finished[0] instanceof Error);
	assert.match(box.textContent, /Do Not Turn the Radio Off/);
	assert.doesNotMatch(box.textContent, /never written, so the radio can always be connected again/);
});

test("restore: a verified restore whose restart read fails is done, restarted by hand", async () => {
	const { box, finished } = await restoreWith({ restartFirmware: async () => { throw new Error("no clean reply"); } });
	assert.deepEqual(finished, [undefined], "recorded as a finished restore");
	assert.match(box.textContent, /complete and verified, but the radio did not restart/);
	assert.doesNotMatch(box.textContent, /Do Not Turn|failed|is restarting/i);
});

test("loader mode: a restart waits for a committed application, fails closed, and a refusal has a way on", () => {
	const src = readFileSync(new URL("../static/js/flasher/c7000ui.js", import.meta.url), "utf8");
	assert.doesNotMatch(src, /stub\.touched = true/, "a loader found running is not assumed to hold a stopped install");
	assert.doesNotMatch(src, /resetChip\(\)/, "no reset around the gate");
	const all = src.slice(src.indexOf("async function restartAll()"), src.indexOf("const runsOn = "));
	const back = src.slice(src.indexOf("async function backToFirst("), src.indexOf("const otherChip = "));
	const calls = (x) => (x.match(/\.restartFirmware\(/g) || []).length;
	assert.equal(calls(src), calls(all) + calls(back), "every restart goes through restartAll, or starts a second chip read as complete");
	assert.match(src, /async function restartRadio\(\) \{\s+[\s\S]{0,100}if \(!c\.stub\) return false;[\s\S]{0,120}await restartAll\(\);\s+await loaderGone\(c\);\s+\} catch \(e\) \{[\s\S]{0,120}return left\(\) \? null : false;/);
	assert.match(src, /const noFirmware = stoppedNotice\(\);/);
	assert.match(src, /function stoppedNotice\(\) \{\s+return S\(\)\.c7\?\.stub\?\.mayBeIncomplete\(\) \|\|/, "the failed install's notice from the one fact");
	assert.doesNotMatch(src, /attachState|readState/, "the write path reads the state once (writeProgram)");
	assert.doesNotMatch(src, /button\([^;]*?, restartNow[,)]/, "no handler gets the click event as an argument");
	assert.match(src, /rom_entry: romEntry\(C\(\), boardId\(\)\)/, "the loader knows the entry its flag must name");
	assert.doesNotMatch(src, /catch\(\(\) => true\)/);
	const now = src.slice(src.indexOf("const restartNow = async"), src.indexOf("const ready = async"));
	assert.match(now, /if \(ok\) return restarted\(\);/);
	assert.match(now, /if \(!wrong\) act\(\.\.\.refusedRestartActions\(restartNow\)\)/);
	assert.doesNotMatch(now, /onReady\(\)/, "a refused restart never continues to the next step");
	assert.match(src, /wrong_radio[\s\S]{0,300}restartNow\(true\)[\s\S]{0,80}leaveLoaderButton\(undefined, null, true\)/);
	const acts = src.slice(src.indexOf("function refusedRestartActions"), src.indexOf("function leaveLoaderButton"));
	assert.match(acts, /flash\.c7\.connect\.try_again/);
	assert.match(acts, /flash\.task\.install/);
	const leave = src.slice(src.indexOf("function leaveLoaderButton"), src.indexOf("export function restartView"));
	assert.match(leave, /if \(!wrong\) box\.append\(\.\.\.refusedRestartActions/);
	assert.equal((src.match(/await restartAll\(\);\t\/\/ read from the radio first/g) || []).length, 2, "install and restore end through the checked restart");
});

// ---- a radio with two SoCs: which one a loader runs on, and a pass left on

const TWO = json("radios.json").radios.find((r) => r.flash.backend === "c7000-stub" && r.flash.second);
const FIRST = TWO.flash.board, SECOND = TWO.flash.second.board, BOARDS = fb.c7000.boards;
const secondCard = { ...TWO, id: SECOND, second_of: TWO.id, flash: { ...TWO.flash.second, via: FIRST } };
const ANSWER = new Uint8Array([0x02, 0x14, 0x00, 0x03]);

// The first SoC's loader has passed the cable. at: what the second one is in, "greeting" (its BL2 offers), "answered" (it
// took the answer, then the load broke off) or "loader" (running, without its settings). left: the pass still on.
// complete: the second SoC has firmware
async function twoChips(t, { at, left = false, complete = true, card = TWO, task = "install" }) {
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const sim = await c7000Simulation(fb.c7000, FIRST, 7000, TWO);
	const progmem = sim.progmem.slice(), app = fb.c7000.app_start;
	progmem.set(new TextEncoder().encode("RadioFoundry"), app + 0x1000);
	const r = new FakeC7000({ progmem, dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200, rx2: { progmem: progmem.slice() }, board: fb.boards[FIRST].debuglink_names[0], clock: 36e6 });
	r.stubEntry = true;
	t.after(() => { r.powerOff(); r.stop(); });
	r.powerOn();
	await sleep(800);
	const log = () => {}, main = new Stub(r.stream, { log });
	await main.enterFromRFoundry(c7ui.stubFor(fb.c7000, FIRST, stubImage.image));
	await main.configure(BOARDS[FIRST].stub_board, c7ui.ledFor(fb.c7000, FIRST));
	await main.passTo(BOARDS[SECOND].stub_board.bridge);
	const s = new Stub(r.stream, { log });
	await s.waitForRom(3000);
	if (at === "answered") await r.stream.write(ANSWER);
	if (at === "loader") await s.loadThroughRom(c7ui.stubFor(fb.c7000, SECOND, stubImage.image), stubImage.load);
	r.progmem.fill(complete ? 0x5A : 0xFF, app, app + 0x1000);
	await sleep(50);
	if (!left) assert.ok(await main.passExit());
	r.events.length = 0;
	r.configs.length = 0;
	const forwards = [], went = [];
	const state = { radio: card, task, forward: (b) => forwards.push(b), data: { fb, radios: [TWO] }, board: fb.boards[card.flash.board], fakeC7: r };
	state.c7 = { log: { add() {}, el: new El("div") }, stream: r.stream, main: left ? null : main };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, stubJson: async () => json("c7000-stub.json"), reset() {}, render() {}, errorText: (e) => e.message,
		next: () => went.push(1), stepsFor: () => ["radio", "build"] });
	return { r, state, forwards, went, main };
}
const buttons = (forwards) => [forwards.at(-1)].flat().filter(Boolean).map((b) => b.textContent);
const until = async (what, f, ms = 15000) => {
	for (const end = Date.now() + ms; !f(); await sleep(20)) if (Date.now() > end) assert.fail(`never: ${what()}`);
};

test("the second SoC's load broke off after it took the answer: the connect step loads it at the next try", async (t) => {
	const { r, state, went } = await twoChips(t, { at: "answered", card: secondCard });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => went.length);
	assert.equal(state.c7.stub.configured.id, BOARDS[SECOND].stub_board.id);
	assert.equal(await state.c7.stub.listensOn(), BOARDS[SECOND].stub_board.uart);
	assert.ok(!r.events.includes("BL2 (second SoC)"), "no new greeting was needed");
});

test("a loader on the other SoC than the firmware is for: said so, nothing configured or written", async (t) => {
	const { r, state, went, forwards } = await twoChips(t, { at: "answered", card: secondCard });
	const listensOn = Stub.prototype.listensOn;
	t.after(() => { Stub.prototype.listensOn = listensOn; });
	Stub.prototype.listensOn = async () => 0;	// the first SoC's loader answers
	const box = c7ui.connectView();
	await until(() => box.textContent, () => /runs on the radio's other chip/.test(box.textContent));
	assert.equal(r.configs.length, 0);
	assert.equal(r.writes, 0);
	assert.equal(state.c7.stub, null);
	assert.equal(went.length, 0);
	assert.equal(forwards.at(-1).textContent, "Try Again");
});

for (const [at, lost] of [["answered", 0], ["greeting", 0], ["answered", 2]]) test(`a pass left on with the second SoC's bootloader behind it (${at}, exit sequences lost: ${lost}): the first SoC's loader has the cable back`, async (t) => {
	const { r, state, forwards } = await twoChips(t, { at, left: true });
	r.faults.exitsLost = lost;
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"), 40000);
	assert.deepEqual(buttons(forwards), ["Continue"]);
	assert.ok(r.events.includes("pass exit") && !r.passUp);
	assert.equal(await state.c7.stub.listensOn(), CABLE_UARTS[1]);
	assert.equal(state.c7.stub.configured.id, BOARDS[FIRST].stub_board.id);
	assert.equal(r.loaded.length, r.passSaved[0].length, "no loader went to the second SoC");
	assert.match(box.textContent, /could not check the firmware of receiver B/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
});

test("the exit sequence goes out before the page listens for the boot ROM, on a radio with two SoCs", async (t) => {
	const { r, forwards } = await twoChips(t, { at: "greeting" });
	r.powerOff();
	const sent = [], write = r.stream.write.bind(r.stream);
	r.stream.write = (d) => { sent.push([...d].join()); return write(d); };
	const box = c7ui.connectView();
	const button = (label) => [forwards.at(-1)].flat().find((b) => b?.textContent === label);
	await until(() => box.textContent, () => button("Recover at Power-On") || button("Radio Is Off"), 30000);
	button("Recover at Power-On")?.click();
	await until(() => box.textContent, () => button("Radio Is Off"));
	sent.length = 0;
	button("Radio Is Off").click();
	await until(() => sent.join(" "), () => sent.includes([...ANSWER].join()));
	assert.equal(sent[0], "126,231,129,24");
	button("Cancel").click();
});

test("restart task: the second SoC has no complete firmware, so nothing is restarted", async (t) => {
	const { r, forwards } = await twoChips(t, { at: "loader", left: true, complete: false, task: "restart" });
	const box = c7ui.restartView();
	await until(() => box.textContent, () => /Do Not Turn/.test(box.textContent));
	await sleep(500);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
	assert.ok(forwards.at(-1));
});

test("a second SoC's loader without its settings: the radio is named by the UART the loader listens on", async (t) => {
	const { r } = await twoChips(t, { at: "loader", left: true });
	const found = await c7ui.leftRunning(r.stream, [TWO], BOARDS);
	assert.equal(found.card, TWO);
	assert.equal(found.board, FIRST);
});

test("Start over while the connect step waits: the wait that fails later goes no further", async (t) => {
	const { r, state, main } = await twoChips(t, { at: "greeting" });
	await main.resetChip();
	await until(() => r.state, () => r.state === "firmware");
	r.stubEntry = false;		// no hand-over: the page restarts the radio and waits for its boot ROM
	const late = [], heard = (e) => late.push(e);
	process.on("unhandledRejection", heard);
	t.after(() => process.off("unhandledRejection", heard));
	const waitForRom = Stub.prototype.waitForRom;
	t.after(() => { Stub.prototype.waitForRom = waitForRom; });
	let end = null;
	Stub.prototype.waitForRom = () => new Promise((_, no) => { end = () => no(new Error("the radio's boot ROM did not answer")); });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => end);
	Object.assign(state, { radio: null, c7: null, forward: () => late.push("a button of the left step") });
	end();
	await sleep(100);
	assert.deepEqual(late, []);
});

test("the second SoC's loader left running, in the second part of an install: no other Continue is asked for", async (t) => {
	const { state, went, forwards } = await twoChips(t, { at: "loader", card: secondCard, complete: false });
	state.chain = {};
	const box = c7ui.connectView();
	await until(() => box.textContent, () => went.length);
	assert.match(box.textContent, /Continuing…/);
	assert.equal(state.c7.how, "attach");
	assert.ok(!forwards.some((f) => [f].flat().some((b) => b?.textContent === "Continue")));
});

test("a loader left running: the page doesn't say it continues while it waits for the user", async (t) => {
	const { forwards } = await twoChips(t, { at: "greeting" });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
	assert.match(box.textContent, /The radio's screen is dark\./);
	assert.doesNotMatch(box.textContent, /Continuing/);
});

test("the backup before an install is called the original firmware's only copy while that firmware is there", async (t) => {
	const read = async (prepare) => {
		const { r, state, forwards } = await twoChips(t, { at: "greeting" });
		prepare(r.progmem, fb.c7000.boards[FIRST].slot[0]);
		const box = c7ui.connectView();
		await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
		const text = c7ui.checkView().textContent;
		state.c7.stopSizing = true;
		return text;
	};
	const slot = (p, at, magic) => p.set(new Uint8Array(Uint32Array.of(magic).buffer), at);
	const original = await read((p, at) => slot(p, at, 0));
	assert.match(original, /only copy of your radio's original firmware/);
	assert.match(original, /required to restore the original firmware/);
	for (const [what, prepare] of [["stopped part way", (p) => p.fill(0xFF, fb.c7000.app_start, fb.c7000.app_start + 0x1000)],
		["complete, without a codec", (p) => p.fill(0xFF, fb.c7000.app_start + 0x400, fb.c7000.app_start + 0x1000)],
		["complete", (p, at) => slot(p, at, fb.c7000.slot_magic)]]) {
		const text = await read(prepare);
		assert.doesNotMatch(text, /only copy|Contains the original firmware/, what);
		assert.match(text, /this backup cannot restore it/, what);
	}
});

test("the cable cut while the second SoC's loader goes in, so the exit sequence is lost too: Try Again ends the pass and goes on", async (t) => {
	const { r, state, went, forwards } = await twoChips(t, { at: "greeting", card: secondCard });
	const write = r.stream.write;
	let cut = false;
	r.stream.write = async (d) => {
		if (cut) return;
		await write.call(r.stream, d);
		if ([...d].join() === [...ANSWER].join()) cut = true;	// B took the answer, then nothing gets through
	};
	const box = c7ui.connectView();
	const again = () => [forwards.at(-1)].flat().find((b) => b?.textContent === "Try Again");
	await until(() => box.textContent, again, 60000);
	assert.ok(r.passUp, "the first SoC still passes the cable");
	assert.match(box.textContent, /Receiver B stopped receiving the update.*Then select Try Again/);
	assert.doesNotMatch(box.textContent, /turn the radio off/);
	r.stream.write = write;
	r.faults.exitsLost = 1;
	again().click();
	await until(() => box.textContent, () => went.length, 30000);
	assert.equal(await state.c7.stub.listensOn(), BOARDS[SECOND].stub_board.uart);
});

test("a pass left on with nothing behind it that answers: the radio is named all the same (Update, Detect Radio)", async (t) => {
	for (const lost of [0, 2]) {
		const { r } = await twoChips(t, { at: "answered", left: true });
		r.faults.exitsLost = lost;
		const found = await c7ui.leftRunning(r.stream, [TWO], BOARDS);
		assert.equal(found?.board, FIRST, `${lost} exit sequences lost`);
		assert.ok(!r.passUp);
	}
});

test("the second SoC's loader answers while the exit sequence is lost: never taken for the first SoC's", async (t) => {
	const { r, main } = await twoChips(t, { at: "loader", left: true });
	r.faults.exitsLost = 2;
	r.faults.exitReplyLost = 1;	// the first SoC's loader is told by the UART it holds
	assert.equal(await main.passExit(), true);
	assert.equal(await main.listensOn(), CABLE_UARTS[1]);
	assert.ok(!r.passUp);
});

test("done step: what the backup holds, by what was on the radio before the install", async (t) => {
	const { FakeVersionRadio } = await import("../static/js/flasher/fake.js");
	for (const [c, text] of [[{}, /To go back to the original firmware, choose Restore/], [{ replaced: true }, /not the complete original firmware/],
		[{ rfoundry: { git: "1a2b3c4d" } }, /the firmware the radio ran before this update/]]) {
		const stream = Object.assign(new FakeVersionRadio(fb.boards[radio.flash.board].debuglink_names[0]).stream(), { received: 0, lineErrors: 0 });
		const state = { radio, task: "install", fakeC7: { stream }, forward() {}, data: { fb, radios: [radio] } };
		c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, errorText: (e) => e.message });
		state.c7 = { log: { add() {}, el: new El("div") }, how: "rfoundry", stream, resetAt: Date.now() - 60000, decision: { mode: "none" }, backupSaved: true, ...c };
		const box = c7ui.doneView();
		box.isConnected = true;
		await until(() => box.textContent, () => /Keep the backup/.test(box.textContent));
		assert.match(box.textContent, text);
	}
});

test("the second SoC's write stopped by a damaged link check: Try Again goes on when the next replies are lost too", async (t) => {
	const { r, state, forwards } = await twoChips(t, { at: "answered", card: secondCard });
	const went = [], failed = [];
	if (!("classList" in El.prototype)) Object.defineProperty(El.prototype, "classList", { get() { return { add() {}, remove() {} }; } });
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, stubJson: async () => json("c7000-stub.json"), reset() {}, render() {}, errorText: (e) => e.message,
		next: () => went.push("next"), back: () => went.push("back"), flashStarted: () => 0, flashMark() {}, flashFinished: (s, e) => { if (e) failed.push(e.message); } });
	c7ui.connectView();
	await until(() => "the connect step", () => went.length);
	state.firmware = { image: installImage(secondCard, 11), source: "second image", manifest: { version: "t" } };
	state.c7.decision = { mode: "keep" };
	state.c7.analysis = {};
	r.faults.probeDamage = 1;
	went.length = 0;
	const box = c7ui.writeView();
	forwards.at(-1).click();
	const again = () => [forwards.at(-1)].flat().find((b) => b?.textContent === "Try Again");
	await until(() => box.textContent, again);
	assert.match(failed[0], /unreliable.*nothing was erased or written/);
	assert.equal(r.writes, 0);
	r.faults.lostHellos = [true, true, false, true, false];	// two at the button, one more as the write starts
	again().click();
	await until(() => `${failed} ${box.textContent}`, () => went.length || failed.length > 1, 40000);
	assert.deepEqual([went, failed.length], [["next"], 1]);
	assert.deepEqual(r.faults.lostHellos, []);
	assert.ok(r.writes > 0);
});


test("the page left twice with the second SoC's install stopped part way: asked through the first one's loader, no restart", async (t) => {
	const { r, state, forwards } = await twoChips(t, { at: "loader", complete: false });	// the pass already ended
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
	assert.deepEqual(buttons(forwards), ["Continue"]);
	assert.match(box.textContent, /no complete firmware/);
	assert.ok(!r.passUp && !r.events.some((e) => /^reset/.test(e)), r.events.join());
	state.c7 = null;
	assert.deepEqual(await c7ui.adoptLeft(r.stream, {}), { committed: false, unknown: false }, "Update says the same");
});

test("the second SoC's loader left with complete firmware, the pass ended: restarted before the first one's restart is offered", async (t) => {
	const { r, forwards } = await twoChips(t, { at: "loader" });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	assert.ok(r.events.includes("reset (second SoC)") && !r.passUp, r.events.join());
	assert.doesNotMatch(box.textContent, /did not restart/);
});

for (const at of ["greeting", "answered"]) test(`the second SoC waits in its BL2 behind a pass that ended (${at}): not confirmed, so no restart, here or on the Update page`, async (t) => {
	const { r, state, forwards } = await twoChips(t, { at });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
	assert.deepEqual(buttons(forwards), ["Continue"]);
	assert.match(box.textContent, /could not check the firmware of receiver B.*Turn the radio off and on/);
	assert.ok(!r.passUp && !r.events.some((e) => /^reset/.test(e)), r.events.join());
	state.c7 = null;
	assert.deepEqual(await c7ui.adoptLeft(r.stream, {}), { committed: false, unknown: true });
	await assert.rejects(c7ui.restartLeft(), /not confirmed/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)));
});

// both chips run or hold complete firmware: the second one answers HELLO_REQ
const bothComplete = async (t, o = {}) => {
	const h = await twoChips(t, { at: "loader", ...o });
	h.r.secondIn = null;	// RadioFoundry runs on it
	return h;
};

test("the second SoC's RadioFoundry answers: Restart Radio restarts the first one alone", async (t) => {
	const { r, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	assert.ok(!r.events.some((e) => /^reset/.test(e)), "nothing restarts by itself");
	forwards.at(-1)[0].click();
	await until(() => box.textContent, () => /restarted into normal mode/.test(box.textContent));
	assert.deepEqual(r.events.filter((e) => /^reset/.test(e)), ["reset"]);
});

test("the first PASS request damaged, unknown to the loader or lost: asked again, never taken for a complete second SoC", async (t) => {
	for (const status of [0x0A, 0x0B, null]) {
		const { r, state, forwards } = await twoChips(t, { at: "loader", complete: false });
		r.faults.passStatus = [status];
		const box = c7ui.connectView();
		await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
		assert.deepEqual(buttons(forwards), ["Continue"], `status ${status}`);
		assert.equal(state.c7.second, "stopped");
		assert.match(box.textContent, /no complete firmware/);
	}
});

test("the first HELLO's reply lost, the second SoC incomplete behind a pass that ended: still asked", async (t) => {
	const { r, state, forwards } = await twoChips(t, { at: "loader", complete: false });
	r.faults.lostHellos = [true];
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
	assert.deepEqual(buttons(forwards), ["Continue"]);
	assert.equal(state.c7.second, "stopped");
});

test("Start over while the second SoC is asked: the cable comes back, nothing restarts", async (t) => {
	const { r, state } = await bothComplete(t);
	r.progmem.fill(0xFF, fb.c7000.app_start, fb.c7000.app_start + 0x1000);	// the first SoC's own install stopped
	const adopted = c7ui.adoptLeft(r.stream, {});
	assert.deepEqual(await adopted, { committed: false, unknown: false }, "the first one is read first");
	r.progmem.fill(0x5A, fb.c7000.app_start, fb.c7000.app_start + 0x1000);
	const secondRuns = Stub.prototype.secondRuns;
	t.after(() => { Stub.prototype.secondRuns = secondRuns; });
	let asked = null;
	Stub.prototype.secondRuns = () => new Promise((yes) => { asked = () => yes(false); });
	const again = c7ui.adoptLeft(r.stream, {}).then(() => "went on", (e) => e.message);
	await until(() => r.events.join(), () => asked && r.passUp);
	const left = c7ui.dropC7();
	asked();
	await left;
	assert.match(await again, /cable was closed/);
	assert.ok(!r.passUp && !r.events.some((e) => /^reset/.test(e)), r.events.join());
	assert.equal(state.c7.second, null);
});

test("an old answer isn't kept: the second SoC stopped, then the session dropped and connected again with both complete", async (t) => {
	const { r, state } = await twoChips(t, { at: "loader", complete: false });
	assert.equal((await c7ui.adoptLeft(r.stream, {})).committed, false);
	assert.equal(state.c7.second, "stopped");
	await c7ui.dropC7();
	r.secondIn = null;
	assert.deepEqual(await c7ui.adoptLeft(r.stream, {}), { committed: true, unknown: false });
});

test("the cable not given back: the text says to leave the radio on", async (t) => {
	const { r } = await bothComplete(t);
	r.faults.exitsLost = 100;
	await assert.rejects(c7ui.adoptLeft(r.stream, {}), /Leave the radio on, check the cable/);
});

test("Restart Radio after a backup: refused while the second SoC has no complete firmware", async (t) => {
	const { r, state, forwards } = await twoChips(t, { at: "loader", left: true, complete: false, task: "backup" });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Continue"));
	state.data.site = { git: "t" };
	globalThis.location ??= { origin: "http://localhost" };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, stubJson: async () => json("c7000-stub.json"), reset() {}, render() {}, errorText: (e) => e.message,
		next() {}, flashStarted: () => 0, flashFinished() {}, flashMark() {}, noteReadout: async () => {}, analysisOffer: () => null });
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	t.after(() => { URL.createObjectURL = made; });
	state.c7.stub.dump = async (mem, a, b) => new Uint8Array(b - a).fill(0xA5);	// the reads aren't tested here
	state.c7.stub.sums = async () => ({});
	const view = c7ui.backupView();
	forwards.at(-1).click();
	await until(() => view.textContent, () => buttons(forwards).some((b) => /Restart/.test(b)));
	const leave = forwards.at(-1);
	let instead = null;
	leave.replaceWith = (el) => { instead = el; };
	leave.click();
	await until(() => view.textContent, () => instead);
	assert.match(instead.textContent, /Do Not Turn.*Receiver B has no complete firmware.*select Install/);
	assert.doesNotMatch(instead.textContent, /Try Again/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
});

test("one HELLO reply lost: the radio is named, and Restart Radio is offered once both chips are checked", async (t) => {
	const { r, forwards } = await bothComplete(t);
	r.faults.lostHellos = [true];
	assert.equal((await c7ui.leftRunning(r.stream, [TWO], BOARDS)).card, TWO);
	r.faults.lostHellos = [true];
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	assert.doesNotMatch(box.textContent, /receiver B/i);
});

test("Install after a refused restart keeps the radio", async (t) => {
	const { state, forwards } = await twoChips(t, { at: "loader", complete: false, task: "restart" });
	const box = c7ui.restartView();
	await until(() => box.textContent, () => /Do Not Turn/.test(box.textContent));
	const install = [forwards.at(-1)].flat().find((b) => b?.textContent === "Install");
	install.click();
	assert.equal(state.step, 1);
	assert.equal(state.radio, TWO);
});

test("a receiver whose installation stopped part way: a backup that can't be read doesn't stop the repair, and says what isn't saved", async (t) => {
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	t.after(() => { URL.createObjectURL = made; });
	globalThis.location ??= { origin: "http://localhost" };
	for (const [incomplete, cal, there] of [[true, true, true], [true, false, true], [false, true, true], [true, true, false]]) {
		const { state, session } = twoChipHost();
		c7ui.writeView();
		state.chain.stage = "check";
		state.chain.want = { progmem: true, cal: true, q128: false };
		state.radio = { ...twoChip, id: twoChip.flash.second.board, second_of: twoChip.id, flash: { ...twoChip.flash.second, via: twoChip.flash.board } };
		state.c7 = { ...session(), analysis: null, decision: null, replaced: true };
		state.c7want = null;
		state.data.site = { git: "t" };
		const reads = [];
		Object.assign(state.c7.stub, { sums: async () => ({}), committed: async () => !incomplete, attach: async () => (there ? {} : null), drain: async () => true,
			dump: async (mem, a, b) => {
				reads.push([mem, a, b]);
				if (b - a > 0x100000) throw new Error("no clean read after 7 tries");
				if (b - a === 0x1000 && !cal) throw new Error("no calibration read");
				return new Uint8Array(b - a).fill(0xA5);
			} });
		const box = c7ui.checkView();
		const said = incomplete && there ? /not saved\. An earlier installation stopped part way/ : /Reading stopped: no clean read/;
		await until(() => box.textContent, () => said.test(box.textContent) && !state.c7.reading);
		assert.equal(/Reading stopped/.test(box.textContent), !(incomplete && there), "complete firmware, or a loader that is gone: the step still stops");
		if (!incomplete || !there) continue;
		assert.ok(state.c7.analysis, "on to the codec");
		assert.ok(reads.some(([, a, b]) => b - a === 0x1000), "the calibration is read by itself");
		assert.equal(/does not change the calibration on the radio/.test(box.textContent), !cal);
	}
});

test("original firmware is never taken for a stopped installation: its backup still has to work", async () => {
	const { state, session } = twoChipHost();
	state.chain = null;
	state.c7 = { ...session(), analysis: null, decision: null, replaced: false };
	Object.assign(state.c7.stub, { sums: async () => ({}), committed: async () => false, drain: async () => true, dump: async () => { throw new Error("no clean read"); } });
	const forwards = [];
	state.forward = (b) => forwards.push(b);
	const box = c7ui.checkView();
	[forwards.at(-1)].flat()[0].click();
	await until(() => box.textContent, () => /Reading stopped/.test(box.textContent));
});

test("receiver B silent behind RadioFoundry: its original firmware is never assumed, and not offered once this page wrote to it", async (t) => {
	for (const ours of [false, true]) {
		const { r, state, main } = await twoChips(t, { at: "greeting", card: secondCard });
		await main.resetChip();
		await until(() => r.state, () => r.state === "firmware");
		r.rx2.stock = true;		// it answers nothing
		r.secondIn = null;
		state.c7.main = null;
		state.secondOurs = ours;
		const box = c7ui.connectView();
		await until(() => box.textContent, () => (ours ? /did not answer through receiver A/ : /never been installed on receiver B/).test(box.textContent), 40000);
		assert.doesNotMatch(box.textContent, /most likely/);
		if (ours) assert.doesNotMatch(box.textContent, /original firmware|Factory Update Mode/);
	}
});

test("the cable not given back while the second SoC is asked: Try Again asks again, and says restarted only after a restart", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	state.c7.second = null;		// as after a connection that was opened again
	r.faults.exitsLost = 100;
	forwards.at(-1)[0].click();
	await until(() => box.textContent, () => buttons(forwards).includes("Try Again"), 40000);
	assert.ok(state.c7.stub, "the first SoC's loader is still the session's");
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
	assert.doesNotMatch(box.textContent, /restarted into normal mode/);
	r.faults.exitsLost = 0;
	[forwards.at(-1)].flat().find((b) => b.textContent === "Try Again").click();
	await until(() => box.textContent, () => /restarted into normal mode/.test(box.textContent), 40000);
	assert.deepEqual(r.events.filter((e) => /^reset/.test(e)), ["reset"]);
});

test("the first chip written while the second one has no complete firmware: the page never says to turn the radio off", async () => {
	for (const task of ["install", "restore"]) {
		const { state, forwards } = twoChipHost({ second: false });
		state.task = task;
		state.c7.second = "stopped";
		state.c7.stub.committed = async () => { throw new Error("refused"); };
		const pm = new Uint8Array(fb.c7000.progmem_size).fill(0xFF).fill(0x11, fb.c7000.app_start, fb.c7000.app_start + 8192);
		state.bundle = { meta: { radio: { name: TWO.name }, firmware_now: { kind: "stock" } },
			parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: "program-memory.bin", complete: true, addr: 0, data: pm }]]) };
		const box = task === "install" ? c7ui.writeView() : c7ui.restoreView();
		forwards.at(-1).click();
		await until(() => box.textContent, () => /Receiver B has no complete firmware/.test(box.textContent));
		assert.doesNotMatch(box.textContent, /Turn the radio off and on/, task);
		assert.doesNotMatch(box.textContent, /radio is restarting/, task);
		assert.deepEqual(buttons(forwards), ["Install"]);
	}
});

test("the first chip written, the second one's answer lost: asked again with Try Again, and the restart then ends the step", async () => {
	for (const task of ["install", "restore"]) {
		const { state, forwards, calls } = twoChipHost({ second: false });
		state.task = task;
		let lost = true;
		Object.assign(state.c7.stub, { committed: async () => { if (lost) throw new Error("no answer"); return true; },
			drain: async () => true, attach: async () => ({}) });
		const pm = new Uint8Array(fb.c7000.progmem_size).fill(0xFF).fill(0x11, fb.c7000.app_start, fb.c7000.app_start + 8192);
		state.bundle = { meta: { radio: { name: TWO.name }, firmware_now: { kind: "stock" } },
			parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: "program-memory.bin", complete: true, addr: 0, data: pm }]]) };
		const box = task === "install" ? c7ui.writeView() : c7ui.restoreView();
		forwards.at(-1).click();
		await until(() => box.textContent, () => /could not check the firmware of receiver B/.test(box.textContent));
		await until(() => buttons(forwards).join(), () => buttons(forwards).includes("Try Again"));
		assert.doesNotMatch(box.textContent, /radio is restarting|but the radio did not restart/, task);
		assert.equal(calls.resets.length, 0);
		assert.ok(buttons(forwards).includes(task === "install" ? "Continue" : "Finish"), "an install goes on to its done step");
		if (task === "install") {
			const done = c7ui.doneView();
			assert.match(done.textContent, /Turn the radio off and on again/);
			assert.doesNotMatch(done.textContent, /is restarting/);
			done.isConnected = true;
			await sleep(0);
			done.isConnected = false;	// the step is left again
		}
		lost = false;
		const acts = forwards.findLast((b) => Array.isArray(b));
		state.c7.second = "complete";	// as the check behind Try Again finds it
		acts.find((b) => b.textContent === "Try Again").click();
		assert.ok(acts.every((b) => b.disabled), "one action at a time");
		assert.equal(state.writing, true);
		await until(() => box.textContent, () => calls.resets.length === 1);
	}
});

test("the cable unplugged while the second SoC is asked: Try Again looks for the radio again", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	state.c7.second = null;
	r.faults.exitsLost = 100;
	forwards.at(-1)[0].click();
	await until(() => box.textContent, () => buttons(forwards).includes("Try Again"), 40000);
	state.c7.stream.lost = true;
	forwards.at(-1).flat().find((b) => b.textContent === "Try Again").click();
	await until(() => state.task, () => state.task === "restart");
	assert.equal(state.step, 1);
	assert.ok(!state.c7?.stream, "the lost port is dropped");
	r.stream.lost = false;
});

test("a second SoC read as stopped stays so when a later answer is lost", async (t) => {
	const { r, state } = await twoChips(t, { at: "loader", complete: false });
	assert.equal((await c7ui.adoptLeft(r.stream, {})).committed, false);
	assert.equal(state.c7.second, "stopped");
	r.faults.exitsLost = 100;
	await assert.rejects(c7ui.restartLeft());
	assert.equal(state.c7.second, "stopped");
});

test("what is known of the second SoC ends with its connection, and with the radio", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	assert.equal(state.c7.second, "complete");
	assert.equal(state.secondOurs, true);
	await state.c7.stub.reopen();	// the cable went away and came back
	assert.equal(state.c7.second, null);
	state.chain = {};
	c7ui.adoptCable(r.stream, {}, null);
	assert.equal(state.secondOurs, true, "one installation of both chips");
	state.chain = null;
	c7ui.adoptCable(r.stream, {}, null);
	assert.equal(state.secondOurs, false);
});

test("repairing a stopped installation: a kept slot no codec is taken from doesn't spare the read that finds one", async (t) => {
	const kept = new Uint8Array(0x18000).fill(0xA5);	// no codec in it
	globalThis.indexedDB = { open() {
		const store = { get: () => ({ result: kept }), put: () => ({}) };
		const db = { close() {}, transaction() { const tr = { objectStore: () => store }; setTimeout(() => tr.oncomplete()); return tr; } };
		const r = { result: db };
		setTimeout(() => r.onsuccess());
		return r;
	} };
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	t.after(() => { delete globalThis.indexedDB; URL.createObjectURL = made; });
	globalThis.location ??= { origin: "http://localhost" };
	const { state, session } = twoChipHost();
	c7ui.writeView();
	state.chain.stage = "check";
	state.chain.want = { progmem: true, cal: true, q128: false };
	state.radio = { ...twoChip, id: twoChip.flash.second.board, second_of: twoChip.id, flash: { ...twoChip.flash.second, via: twoChip.flash.board } };
	state.c7 = { ...session(), analysis: null, decision: null, replaced: true };
	state.c7want = null;
	state.data.site = { git: "t" };
	let whole = false;
	Object.assign(state.c7.stub, { sums: async () => ({}), committed: async () => false, attach: async () => ({}), drain: async () => true,
		dump: async (mem, a, b) => {
			whole ||= b - a > 0x100000;
			if (b - a > 0x100000) throw new Error("no clean read after 7 tries");
			return new Uint8Array(b - a).fill(0xA5);
		} });
	const box = c7ui.checkView();
	await until(() => box.textContent, () => state.c7.analysis);
	assert.ok(whole, "the program memory was read for its codec");
});

test("a verified write: one screen wake lock at a time, released at its end; incomplete firmware restored offers Install", async (t) => {
	const nav = Object.getOwnPropertyDescriptor(globalThis, "navigator");
	let held = 0;
	Object.defineProperty(globalThis, "navigator", { configurable: true, value: { wakeLock: { request: async () => { held++; return { release: async () => { held--; } }; } } } });
	t.after(() => (nav ? Object.defineProperty(globalThis, "navigator", nav) : delete globalThis.navigator));
	const { state, forwards } = twoChipHost({ second: false });
	state.task = "restore";
	Object.assign(state.c7.stub, { committed: async () => false, mayBeIncomplete: () => true, restartFirmware: async () => { throw new Error("no complete firmware"); } });
	const pm = new Uint8Array(fb.c7000.progmem_size).fill(0xFF).fill(0x11, fb.c7000.app_start + 0x1000, fb.c7000.app_start + 8192);
	state.bundle = { meta: { radio: { name: TWO.name }, firmware_now: { kind: "stock" } },
		parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: "program-memory.bin", complete: true, addr: 0, data: pm }]]) };
	const box = c7ui.restoreView();
	forwards.at(-1).click();
	await until(() => box.textContent, () => /Do Not Turn/.test(box.textContent) && buttons(forwards).includes("Install"));
	assert.doesNotMatch(box.textContent, /could not check the firmware of receiver B|Turn the radio off and on/);
	assert.equal(held, 0);
});

test("the radio switched off after the cable was not given back: Try Again looks for the radio again, not the same refusal", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	state.c7.second = null;
	r.faults.exitsLost = 100;
	forwards.at(-1)[0].click();
	await until(() => box.textContent, () => buttons(forwards).includes("Try Again"), 40000);
	const n = forwards.length;
	forwards.at(-1).flat().find((b) => b.textContent === "Try Again").click();
	await until(() => box.textContent, () => forwards.length > n && buttons(forwards).includes("Try Again"), 60000);
	assert.notEqual(state.task, "restart", "one more lost exit sequence doesn't drop a radio that is still on");
	r.powerOff();
	forwards.at(-1).flat().find((b) => b.textContent === "Try Again").click();
	await until(() => state.task, () => state.task === "restart", 60000);
});

test("both chips written, the restart refused: no heading of the last step says that the receivers are restarting", async () => {
	for (const byHand of [true, false]) {
		const { state } = twoChipHost();
		c7ui.writeView();
		state.chain.stage = "done";
		state.stepName = "done";
		state.c7.byHand = byHand;
		const box = c7ui.doneView();
		state.c7 = null;	// the step is left: its check ends
		assert.equal(/Both receivers are restarting/.test(box.textContent), !byHand);
		assert.equal(/Turn the radio off and on again/.test(box.textContent), byHand);
	}
});

test("lost exit sequences are counted within a connection, and only until the cable comes back", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	const c = state.c7;
	c.stuck = 1;
	await c.stub.reopen();
	assert.equal(c.stuck, 0, "the cable went away and came back");
	c.stuck = 1;
	c.second = null;
	forwards.at(-1)[0].click();	// the check of the second SoC ends its pass
	await until(() => box.textContent, () => /restarted into normal mode/.test(box.textContent), 40000);
	assert.equal(c.stuck, 0);
	const again = await bothComplete(t);
	const d = again.state.c7;
	Object.assign(d, { stuck: 1, second: null });
	const passExit = Stub.prototype.passExit;
	t.after(() => { Stub.prototype.passExit = passExit; });
	let after = null;
	Stub.prototype.passExit = async function (...a) { const ok = await passExit.apply(this, a); setTimeout(() => { after ??= d.stuck; }); return ok; };
	await c7ui.adoptLeft(again.r.stream, {});
	await sleep(20);
	assert.equal(after, 0, "an exit that worked");
	d.stuck = 1;
	await c7ui.dropC7();
	assert.equal(d.stuck, 0, "the session dropped");
});

test("the cable lost while the radio is asked to restart: never said to be restarted", async (t) => {
	const { r, state } = await bothComplete(t);
	assert.deepEqual(await c7ui.adoptLeft(r.stream, {}), { committed: true, unknown: false });
	const poke = Stub.prototype.poke;
	t.after(() => { Stub.prototype.poke = poke; });
	Stub.prototype.poke = async () => { throw new Error("The device has been lost."); };
	await assert.rejects(c7ui.restartLeft(), /has been lost/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
	Stub.prototype.poke = poke;
	// the port gone while the request itself leaves
	const send = Stub.prototype.sendNoReply;
	t.after(() => { Stub.prototype.sendNoReply = send; });
	Stub.prototype.sendNoReply = async function () { this.s.lost = true; };
	await assert.rejects(c7ui.restartLeft(), /lost while the radio was asked to restart/);
	r.stream.lost = false;
	Stub.prototype.sendNoReply = send;
	// damaged on the way: the loader says so, and is asked again
	r.faults.resetDamage = 2;
	await c7ui.restartLeft();
	assert.deepEqual(r.events.filter((e) => /^reset/.test(e)), ["reset"]);
});

test("the request to restart damaged each time: an error, no restart claimed", async (t) => {
	const { r } = await bothComplete(t);
	await c7ui.adoptLeft(r.stream, {});
	for (const status of [0x0A, 0x0B, 0x05]) {
		Object.assign(r.faults, { resetDamage: 3, resetStatus: status });
		await assert.rejects(c7ui.restartLeft(), /came damaged each time/);
	}
	Object.assign(r.faults, { resetDamage: 1, resetSilent: true });	// nothing says that it was damaged
	await assert.rejects(c7ui.restartLeft(), /loader still answers/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
});

test("the second SoC restarted, the first one's restart lost: said so, and Try Again restarts the first one alone", async (t) => {
	const { r, state, forwards } = await twoChips(t, { at: "loader", left: true, card: secondCard });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"), 40000);
	r.faults.exitsLost = 100;
	forwards.at(-1)[0].click();
	await until(() => box.textContent, () => r.events.includes("reset (second SoC)") && buttons(forwards).includes("Try Again"), 40000);
	assert.ok(state.c7.firstLeft);
	assert.doesNotMatch(box.textContent, /restarted into normal mode/);
	r.faults.exitsLost = 0;
	[forwards.at(-1)].flat().find((b) => b.textContent === "Try Again").click();
	await until(() => box.textContent, () => /restarted into normal mode/.test(box.textContent), 40000);
	assert.deepEqual(r.events.filter((e) => /^reset/.test(e)), ["reset (second SoC)", "reset"]);
});

test("Try Again after a failed write: one write at a time, Back waits; a stopped receiver B keeps the radio on", async () => {
	const { state, forwards } = twoChipHost({ second: false });
	const write = state.c7.stub.writeProgram;
	let go = null, runs = 0;
	state.c7.stub.writeProgram = async (...a) => {
		if (!runs++) throw new Error("the cable is unreliable");
		await new Promise((ok) => { go = ok; });
		return write(...a);
	};
	state.navBack = new El("button");
	state.c7.second = "stopped";
	const box = c7ui.writeView();
	forwards.at(-1).click();
	await until(() => box.textContent, () => buttons(forwards).join() === "Try Again");
	assert.match(box.textContent, /Do Not Turn the Radio Off/);
	assert.doesNotMatch(box.textContent, /turn it off/);
	assert.equal(state.navBack.disabled, false);
	const again = forwards.at(-1);
	again.click();
	await until(() => box.textContent, () => go);
	assert.ok(again.disabled && forwards.at(-1).disabled && forwards.at(-1) !== again);
	assert.equal(state.navBack.disabled, true);
	go();
	await until(() => box.textContent, () => state.navBack.disabled === false);
	state.c7 = null;
});

test("the restart is confirmed only by a loader that is silent on a cable that is still there", async (t) => {
	const { r, state } = await bothComplete(t);
	const again = () => c7ui.adoptLeft(r.stream, {});
	await again();
	// the request lost without a word, and every HELLO after it damaged: the loader's own refusals show that it runs
	Object.assign(r.faults, { resetDamage: 1, resetSilent: true });
	const request = Stub.prototype.request;
	t.after(() => { Stub.prototype.request = request; });
	let asked = 0;
	Stub.prototype.request = async function (op, p, o) {
		if (op !== 0x01 || o?.timeout !== 400) return request.call(this, op, p, o);
		asked++;
		throw Object.assign(new Error("no clean reply"), { transport: true, answered: 0x0A });
	};
	await assert.rejects(c7ui.restartLeft(), /loader still answers/);
	assert.equal(asked, 1);
	// the cable lost while the page waits
	Object.assign(r.faults, { resetDamage: 1 });
	Stub.prototype.request = async function (op, p, o) {
		if (op === 0x01 && o?.timeout === 400) { this.s.lost = true; throw Object.assign(new Error("no clean reply"), { transport: true, answered: 0 }); }
		return request.call(this, op, p, o);
	};
	await assert.rejects(c7ui.restartLeft(), /lost before the restart was confirmed/);
	r.stream.lost = false;
	Stub.prototype.request = request;
	// the cable takes no data: nothing was asked, so nothing is confirmed
	Object.assign(r.faults, { resetDamage: 1 });
	const answer = (make) => async function (op, p, o) {
		if (op === 0x01 && o?.timeout === 400) throw make();
		return request.call(this, op, p, o);
	};
	Stub.prototype.request = answer(() => new Error("stalled"));
	await assert.rejects(c7ui.restartLeft(), /stalled/);
	assert.ok(!r.events.some((e) => /^reset/.test(e)), r.events.join());
	assert.ok(!state.writing);
	// the loader's reply with its status damaged
	Object.assign(r.faults, { resetDamage: 1 });
	Stub.prototype.request = answer(() => Object.assign(new Error("refused: status 0x45"), { status: 0x45 }));
	await assert.rejects(c7ui.restartLeft(), /loader still answers/);
	// a cable that echoes the request: no loader in that
	r.faults.resetSilent = false;
	Stub.prototype.request = answer(() => Object.assign(new Error("refused: status 0x1"), { status: 0x01 }));
	await c7ui.restartLeft();
	assert.deepEqual(r.events.filter((e) => /^reset/.test(e)), ["reset"]);
});

test("Start Over while a restart is confirmed: the next session keeps its cable and nothing is drawn", async (t) => {
	const { r, state, forwards } = await bothComplete(t);
	state.navBack = new El("button");
	const leaving = new Set(), win = { ...globalThis.window };
	t.after(() => Object.assign(globalThis.window, win));
	Object.assign(globalThis.window, { addEventListener: (ev, f) => leaving.add(f), removeEventListener: (ev, f) => leaving.delete(f) });
	const box = c7ui.connectView();
	await until(() => box.textContent, () => buttons(forwards).includes("Restart Radio"));
	forwards.at(-1)[0].click();
	await until(() => r.events.join(), () => r.events.includes("reset"));
	assert.equal(state.navBack.disabled, true);
	const n = forwards.length;
	assert.ok(leaving.size, "closing the page asks first");
	state.writing = false;
	state.c7 = null;		// as Start Over leaves it, then the next step takes the cable
	c7ui.adoptCable(r.stream, {}, null);
	await sleep(3500);
	assert.equal(state.c7.stream, r.stream);
	assert.equal(leaving.size, 0, "and no longer does");
	assert.equal(forwards.length, n);
	assert.doesNotMatch(box.textContent, /restarted into normal mode/);
});

test("between two receivers written in update mode: Start Over asks and Back is gone, also after the step is drawn again", async () => {
	const { backendOf } = await import("../static/js/flasher/backends.js");
	const { state } = twoChipHost({ second: false });
	const b = backendOf(state.radio);
	state.chain = null;
	assert.ok(!b.halfInstalled() && !b.noBack("write"));
	state.c7.oneWritten = true;
	assert.ok(!b.noBack("codec"), "on the write step only");
	assert.ok(b.halfInstalled() && b.noBack("write"));
	state.c7 = null;
	assert.ok(!b.halfInstalled() && !b.noBack("write"));
	for (const stage of ["connect", "check"]) {
		state.chain = { stage };
		assert.ok(b.halfInstalled() && b.noBack("write"), stage);
		assert.ok(b.noBack("done") && !b.noBack("symptom"), "Troubleshooting can be left");
	}
	state.chain = { stage: "write" };
	assert.ok(!b.halfInstalled());
	state.chain = null;
});

test("the done step drawn again after its check let go of the cable: the cable is opened again and the radio asked", async () => {
	let asked = 0;
	const stream = { buf: new Uint8Array(0), received: 0, lineErrors: 0, clear() {}, take: () => new Uint8Array(0), async close() {}, async write() { asked++; } };
	const state = { radio, task: "install", fakeC7: { stream }, forward() {}, data: { fb } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, errorText: (e) => e.message });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, resetAt: Date.now() - 5000 };
	const box = c7ui.doneView();
	await until(() => box.textContent, () => asked > 0);
	assert.equal(state.c7.stream, stream);
	state.c7 = null;	// left: the check ends
});
