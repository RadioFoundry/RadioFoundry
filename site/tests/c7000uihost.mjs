// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the c7000ui tests share: a small page, the radios' records and simulated radios on a cable

import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

// ---- just enough DOM for dom.js h() and the radio picture
export class El {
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
export const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), createElementNS: (ns, t) => new El(t), body: new El("body"),
	getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };

export const c7ui = await import("../static/js/flasher/c7000ui.js");
export const c7 = await import("../static/js/flasher/c7000.js");

export const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
export const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
export const fb = json("flash-boards.json");
export const radio = json("radios.json").radios.find((r) => fb.c7000.boards[r.id]);
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// ---- leaving loader mode (#352, #353), against the simulated radio

export const { FakeC7000, c7000Simulation } = await import("../static/js/flasher/fakec7000.js");
export const { Stub, stubImages, CABLE_UARTS } = await import("../static/js/flasher/stub.js");
export const stubImage = stubImages(json("c7000-stub.json"));

// A radio whose loader runs already, as after a backup interrupted by a cable pull or a closed tab
export async function loaderRunning(t, state) {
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
export const all = (el) => [el, ...(el.children || []).filter((c) => c instanceof El).flatMap(all)];

// A radio with a second chip (flash.second): the write step installs both, one after the other (c7000ui.js S.chain)
export const twoChip = json("radios.json").radios.find((r) => r.flash.second && fb.c7000.boards[r.id]);
export const installImage = (r, seed) => {
	const img = Uint8Array.from({ length: 8192 }, (_, i) => (i * seed + 1) & 0xFF);
	const fs = r.flash.bl2;
	if (fs) {	// an install image: the BL2's signature, then RadioFoundry's reset handler (iap.js checkInstallImage)
		img.set(fs.head.match(/../g).map((x) => parseInt(x, 16)), 0);
		img.set([0x80, 0xC0, 0x20, 0x70], fs.size);
	}
	return img;
};
export function twoChipHost({ second = true } = {}) {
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

// A cable session as the connect step finds it when the task already opened the cable: nothing answers on it
export function deadCable(state, stream) {
	state.c7 = { log: { add() {}, el: new El("div") }, stream };
	delete state.fakeC7;
}

// The page needs the DOM, so its restart path is checked in its source: a loader found left running says nothing about
// the flash (read from the radio instead), no restart reaches a radio whose application's start sector reads blank or
// can't be read, and a refused restart offers Try Again or Install, never Continue, and nothing on a wrong radio
// The restore view with a stand-in loader: stub fields override the defaults
export async function restoreWith(stub) {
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

// ---- a radio with two SoCs: which one a loader runs on, and a pass left on

export const TWO = json("radios.json").radios.find((r) => r.flash.backend === "c7000-stub" && r.flash.second);
export const FIRST = TWO.flash.board, SECOND = TWO.flash.second.board, BOARDS = fb.c7000.boards;
export const secondCard = { ...TWO, id: SECOND, second_of: TWO.id, flash: { ...TWO.flash.second, via: FIRST } };
export const ANSWER = new Uint8Array([0x02, 0x14, 0x00, 0x03]);

// The first SoC's loader has passed the cable. at: what the second one is in, "greeting" (its BL2 offers), "answered" (it
// took the answer, then the load broke off) or "loader" (running, without its settings). left: the pass still on.
// complete: the second SoC has firmware
export async function twoChips(t, { at, left = false, complete = true, card = TWO, task = "install" }) {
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
export const buttons = (forwards) => [forwards.at(-1)].flat().filter(Boolean).map((b) => b.textContent);
export const until = async (what, f, ms = 15000) => {
	for (const end = Date.now() + ms; !f(); await sleep(20)) if (Date.now() > end) assert.fail(`never: ${what()}`);
};

// both chips run or hold complete firmware: the second one answers HELLO_REQ
export const bothComplete = async (t, o = {}) => {
	const h = await twoChips(t, { at: "loader", ...o });
	h.r.secondIn = null;	// RadioFoundry runs on it
	return h;
};
