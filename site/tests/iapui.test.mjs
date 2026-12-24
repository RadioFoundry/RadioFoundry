// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The factory update mode's write step (iapui.js iapPanel) against a small stand-in for the DOM: a step the user left
// while the page listens for update mode stops listening and draws nothing. The stock console route against a simulated
// radio: the hardware variant it reports decides what the page offers. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

// ---- just enough DOM for dom.js h(); isConnected: in the page (attach / detach)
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
	append(...cs) { for (const c of cs) { if (c instanceof El) c.parent = this; this.children.push(c instanceof El ? c : { text: String(c) }); } }
	querySelector(sel) {
		for (const c of this.children) {
			if (!(c instanceof El)) continue;
			if (sel.startsWith(".") && c.className.split(" ").includes(sel.slice(1))) return c;
			const deeper = c.querySelector(sel);
			if (deeper) return deeper;
		}
		return null;
	}
	replaceWith(el) {
		const sibs = this.parent?.children, i = sibs ? sibs.indexOf(this) : -1;
		if (i < 0) return;
		el.parent = this.parent;
		sibs[i] = el;
	}
	showModal() {}
	close() {}
	remove() { document.body.children = document.body.children.filter((c) => c !== this); }
	replaceChildren(...cs) { this.children = []; this.append(...cs); }
	setAttribute(k, v) { this.attrs[k] = v; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	click() { for (const f of this.listeners.click || []) f({ preventDefault() {} }); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	get firstChild() { return this.children[0]; }
	get childNodes() { return this.children; }
}
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: new El("body"), getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };

const { makeStockRoutes, variantWarning } = await import("../static/js/flasher/iapui.js");
const { h } = await import("../static/js/flasher/dom.js");

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const C = json("flash-boards.json").c7000;
// a radio on the Baofeng updater, found by what it is, not by name
const radio = json("radios.json").radios.find((r) => r.flash.update_mode === "baofeng");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// the no-codec dialog (nocodec.js) open on the page, and its button by label
const dialog = () => document.body.children.find((c) => c.tagName === "DIALOG") || null;
function answer(label) {
	const find = (el) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c) : null)).find(Boolean));
	find(dialog()).click();
}

function route(r = radio, host = {}) {
	const state = { c7: { log: { add() {}, el: new El("div") } }, radio: r, forward: null };
	const forwards = [];
	const S = () => state;
	state.forward = (b) => forwards.push(b);
	// found: resolves the listening as the radio entering update mode does (bfloader.js ready)
	const calls = { made: 0, listen: 0, write: 0, aborted: false, found: null };
	const loader = () => {
		calls.made++;
		const l = {
			s: state.c7.stream, ready: false,
			listen: (ms, { signal }) => new Promise((resolve, reject) => {
				calls.listen++;
				calls.found = () => { l.ready = true; resolve({ id: "x" }); };
				calls.fail = reject;
				signal.addEventListener("abort", () => { calls.aborted = true; reject(new Error("stopped")); });
			}),
			write: async () => { calls.write++; await host.onWrite?.(l); l.ready = false; },
		};
		return l;
	};
	const ctx = { flashStarted: () => 0, flashFinished() {}, flashMark() {}, errorText: (e) => e.message, helpLink: () => null, next() {},
		render() { state.rendered = (state.rendered || 0) + 1; },
		back(n = 1) { state.step -= n; this.render(); } };	// as c7000ui.js gives it (chainBack, no second chip here)
	const routes = makeStockRoutes({ S, ctx, C: () => C, boardId: () => r.flash.board, session: () => state.c7, busy: async () => {},
		loader, fill: (el, ...p) => el.replaceChildren(...p.flat().filter(Boolean)), stubImage: async () => new Uint8Array(64), ...host });
	return { state, forwards, calls, routes };
}

// a whole program memory backup with an application in it
function backup() {
	const p = new Uint8Array(C.progmem_size).fill(0xFF);
	for (let i = C.app_start; i < C.app_start + 4096; i++) p[i] = (i * 7) & 0xFF;
	return p;
}

test("factory update mode: leaving the step while the page listens stops the listening and draws nothing", async () => {
	assert.ok(radio, "a Baofeng-loader radio in radios.json");
	const { forwards, calls, routes } = route();
	let done = 0;
	const box = routes.iapRestoreView(backup(), null, () => done++);
	box.isConnected = true;
	const go = forwards.at(-1);
	go.click();
	await sleep(10);
	assert.equal(calls.listen, 1);
	const shown = forwards.length;
	box.isConnected = false;	// Back: the panel is off the page
	await sleep(400);
	assert.ok(calls.aborted, "the listening was stopped");
	assert.equal(calls.write, 0, "nothing written");
	assert.equal(forwards.length, shown, "nothing put in the nav bar of the step that replaced it");
	assert.equal(done, 0);

	// Start over: a new session, the same
	const r2 = route();
	const box2 = r2.routes.iapRestoreView(backup(), null, () => {});
	box2.isConnected = true;
	r2.forwards.at(-1).click();
	await sleep(10);
	r2.state.c7 = { log: { add() {}, el: new El("div") } };
	await sleep(400);
	assert.ok(r2.calls.aborted && r2.calls.write === 0);
});

test("factory update mode: a session without its cable, or with a lost or faulty one, opens it again before it listens", async () => {
	for (const stream of [null, { lost: true }, { lost: false, fault: new Error("stalled") }]) {
		let opened = 0, refuse = true;
		const r = route(radio, { reopen: async () => {
			opened++;
			if (refuse) throw Object.assign(new Error("no port selected"), { name: "NotFoundError" });
			return (r.state.c7.stream = { lost: false });
		} });
		r.state.c7.stream = stream;
		const box = r.routes.iapRestoreView(backup(), null, () => {});
		box.isConnected = true;
		r.forwards.at(-1).click();
		await sleep(10);
		assert.deepEqual([opened, r.calls.made], [1, 0], "no cable chosen: nothing listens");
		refuse = false;
		r.forwards.at(-1).click();	// Try Again
		await sleep(10);
		assert.deepEqual([opened, r.calls.made, r.calls.listen], [2, 1, 1], "listens on the cable just opened");
		box.isConnected = false;
		await sleep(300);
	}
});

// A reopen the browser refuses because the device went away says so; only a canceled chooser says nothing
test("factory update mode: a reopen refused for a disconnected device shows why", async () => {
	const r = route(radio, { reopen: async () => { throw Object.assign(new Error("The device has been disconnected."), { name: "NotFoundError" }); } });
	r.state.c7.stream = null;
	const box = r.routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	r.forwards.at(-1).click();
	await sleep(10);
	assert.match(box.textContent, /disconnected/i);
	box.isConnected = false;
	await sleep(300);
});

test("factory update mode: on the page, Cancel stops the listening and offers the step again", async () => {
	const { forwards, calls, routes } = route();
	const box = routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	forwards.at(-1).click();
	await sleep(10);
	forwards.at(-1).click();	// Cancel
	await sleep(50);
	assert.ok(calls.aborted && calls.write === 0);
	assert.match(forwards.at(-1).textContent, /\S/, "a button to start again");
});

test("factory update mode: a loader that identified itself is kept for the next try, never listened for again", async () => {
	// the radio answers steps 1-3 once per power-on (hardware-dm32.md 13.2)
	const { state, forwards, calls, routes } = route();
	const box = routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	forwards.at(-1).click();
	await sleep(10);
	box.isConnected = false;	// Back, as the radio reports update mode
	calls.found();
	await sleep(50);
	assert.equal(calls.write, 0, "nothing written from a step no longer on the page");
	assert.ok(state.c7.loader.ready);
	// the step again, same session: the kept loader writes, nothing listens
	let done = 0;
	const again = routes.iapRestoreView(backup(), null, () => done++);
	again.isConnected = true;
	forwards.at(-1).click();
	await sleep(1500);
	assert.deepEqual([calls.made, calls.listen, calls.write, done], [1, 1, 1, 1]);
	// after a write the next try makes a new loader and listens (the user switches the radio off and on with the keys)
	forwards.length = 0;
	const third = routes.iapRestoreView(backup(), null, () => {});
	third.isConnected = true;
	forwards.at(-1).click();
	await sleep(10);
	assert.deepEqual([calls.made, calls.listen], [2, 2]);
	third.isConnected = false;
	await sleep(300);
});

test("factory update mode: while the loader's rate is measured the status says so, then shows what it showed before", async () => {
	const seen = [];
	const { forwards, calls, routes } = route(radio, {
		onWrite: async (l) => {
			const text = () => box.textContent;
			const before = text();
			l.onTune(true);
			seen.push(text().includes("Finding the radio's connection speed"));
			l.onTune(false);
			seen.push(text() === before);
		},
	});
	const box = routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	forwards.at(-1).click();
	await sleep(10);
	calls.found();
	await sleep(1500);
	assert.equal(calls.write, 1);
	assert.deepEqual(seen, [true, true]);
});

test("factory update mode: a second data step failure in a row on one cable says the cable loses data", async () => {
	const { state, forwards, calls, routes } = route();
	const fault = { e: null };
	const box = routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	const text = (el) => el.textContent;
	const tryOnce = async (e) => {
		fault.e = e;
		forwards.at(-1).click();
		await sleep(10);
		state.c7.loader.write = async () => { calls.write++; throw fault.e; };
		calls.found();
		await sleep(50);
		return text(box);
	};
	const blockLost = () => Object.assign(new Error("step 8, block 1: answered nothing after 5 tries"), { block: 1 });
	assert.doesNotMatch(await tryOnce(blockLost()), /Cable Problem Detected/, "one failure may be the radio or a slip");
	const second = await tryOnce(blockLost());
	assert.match(second, /Cable Problem Detected[^]*2 tries in a row[^]*Use another cable/);
	assert.doesNotMatch(second, /Select Try Again, then turn the radio off/, "no retry steps before the cable change");
	// a failure that is not a lost block starts the count again
	assert.doesNotMatch(await tryOnce(new Error("step 1: no answer")), /Cable Problem Detected/);
	assert.doesNotMatch(await tryOnce(blockLost()), /Cable Problem Detected/);
	// block numbers wrap at 256: a lost block 0 is a lost block too
	assert.match(await tryOnce(Object.assign(new Error("step 8, block 0: answered nothing after 5 tries"), { block: 0 })), /2 tries in a row/);
	// another cable (a new stream) starts the count again
	state.c7.stream = {};
	assert.doesNotMatch(await tryOnce(blockLost()), /Cable Problem Detected/);
	// a loader that wrote four times by itself: the cable is named after this one installation
	state.c7.stream = {};
	assert.match(await tryOnce(Object.assign(blockLost(), { tries: 4 })), /Cable Problem Detected[^]*4 tries in a row[^]*Use another cable/);
	// while it writes again, the page says so
	state.c7.stream = {};
	forwards.at(-1).click();
	await sleep(10);
	const during = [];
	state.c7.loader.write = async (image, { onPhase }) => {
		for (const run of [1, 2]) for (const p of ["erase", "write"]) { onPhase(p, { run, runs: 4 }); during.push(/starting the write again\. This is attempt 2 of 4/.test(text(box))); }
		throw blockLost();
	};
	calls.found();
	await sleep(50);
	assert.deepEqual(during, [false, false, true, true]);
	box.isConnected = false;
	await sleep(300);
});

test("factory update mode: a wait ended by another radio's loader gives no explanation of what the cable carried", async () => {
	const { state, forwards, calls, routes } = route();
	state.c7.stream = { received: 0, lineErrors: 0 };
	const box = routes.iapRestoreView(backup(), null, () => {});
	box.isConnected = true;
	const endWith = async (e) => {
		forwards.at(-1).click();
		await sleep(10);
		state.c7.stream.received += 40;
		calls.fail(e);
		await sleep(50);
		return box.textContent;
	};
	const other = await endWith(new Error("step 3 (model): the radio's loader is \"X\", not \"Y\": this is another radio"));
	assert.match(other, /this is another radio/);
	assert.doesNotMatch(other, /The cable carried a signal/);
	// a wait that ran out does explain it
	assert.match(await endWith(Object.assign(new Error("the radio did not report update mode"), { code: "no-update-mode" })), /The cable carried a signal/);
	box.isConnected = false;
	await sleep(300);
});

// ---- the hardware variant on the stock console route (a radio with a stock console and variants, found by its data)

const stockRadio = json("radios.json").radios.find((r) => r.flash.stock_console && r.variants?.length);
const { FakeC7000, c7000Simulation, fakeC7000Options } = await import("../static/js/flasher/fakec7000.js");
const { BUILDS, FLASH_BASE } = await import("../static/js/flasher/usmart.js");
const { stubImages } = await import("../static/js/flasher/stub.js");
const diag = await import("../static/js/diag.js");

// Field: a two-receiver radio on a cable that never carries a NAND page whole, so the receiver's update mode answers
// but is never told apart from the other's
test("both receivers: an update mode whose pages never arrive whole says to check the cable", { timeout: 60000 }, async (t) => {
	const two = json("radios.json").radios.find((x) => x.flash?.second && C.boards[x.flash.board]);
	const sim = await c7000Simulation(C, two.id, 7000, two);
	const simB = await c7000Simulation(C, two.flash.second.board, 7001);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 50, bootTime: 50, ...fakeC7000Options(two, json("flash-boards.json")),
		rx2: { progmem: simB.progmem.slice(), stock: true } });
	t.after(() => r.stop());
	const send = r.send.bind(r);
	r.send = (b) => send(b.length === 0x800 ? b.slice(1) : b);	// every page a byte short
	r.powerOn({ keys: true });
	await sleep(100);
	const { state, routes } = route(two, { cableBanner: () => null });
	state.c7.stream = r.stream;
	state.c7.mainPrint = "x";	// the main receiver is known: only a read of its pages tells it
	const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
	state.firmware = { image, source: "a build", manifest: {}, second: { image } };
	state.c7.decision = { mode: "none" };
	const box = routes.iapBothView();
	box.isConnected = true;
	const find = (el, label) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c, label) : null)).find(Boolean));
	find(box, "Install").click();
	await sleep(0);
	answer("Install Anyway");
	let text = "";
	for (let k = 0; k < 400 && !/does not arrive intact/.test(text); k++) {
		await sleep(100);
		text = box.textContent;
	}
	assert.match(text, /does not arrive intact through this cable/);
	assert.doesNotMatch(text, /has not answered/);
	// update mode gone (the radio switched off): what the page said of its pages goes with it, at once, not only when
	// the silence hint replaces it
	r.powerOff();
	for (let k = 0; k < 200 && /does not arrive intact/.test(text); k++) {
		await sleep(100);
		text = box.textContent;
	}
	assert.doesNotMatch(text, /does not arrive intact/);
	const waits = diag.trail(200).map((l) => l.match(/update mode wait: (\S+)/)?.[1]).filter(Boolean);
	assert.equal(waits[waits.lastIndexOf("flash.both.unreadable") + 1], "null");
	box.isConnected = false;
	await sleep(600);
});

// The wait for update mode goes on from where it was after the cable comes back, however long the user took to select
// Continue
test("both receivers: a cable plugged back in after a long time away still gets the whole wait", { timeout: 40000 }, async (t) => {
	const two = json("radios.json").radios.find((x) => x.flash?.second && C.boards[x.flash.board]);
	const sim = await c7000Simulation(C, two.id, 7000, two);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 50, bootTime: 50, ...fakeC7000Options(two, json("flash-boards.json")) });
	t.after(() => r.stop());
	const realNow = Date.now;
	let away = 0;
	Date.now = () => realNow() + away;
	t.after(() => { Date.now = realNow; });
	// as c7000ui.js reopens: the old cable dropped first, then the chooser. The first try finds the port in use, the
	// second is canceled, the third takes longer than the whole wait in the chooser
	let reopens = 0;
	const named = (name, message) => Object.assign(new Error(message), { name });
	const { state, routes } = route(two, { cableBanner: () => null, reopen: async () => {
		state.c7.stream = null;
		if (++reopens === 1) throw named("NetworkError", "Failed to open serial port.");
		if (reopens === 2) throw named("NotFoundError", "No port selected by the user.");
		away += 200000;
		r.stream.lost = false;
		return (state.c7.stream = r.stream);
	} });
	state.c7.stream = r.stream;
	state.c7.mainPrint = "x";
	const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
	state.firmware = { image, source: "a build", manifest: {}, second: { image } };
	state.c7.decision = { mode: "none" };
	const box = routes.iapBothView();
	box.isConnected = true;
	const find = (el, label) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c, label) : null)).find(Boolean));
	find(box, "Install").click();
	await sleep(0);
	answer("Install Anyway");
	await sleep(300);
	r.stream.lost = true;
	for (let k = 0; k < 50 && !/cable was disconnected/.test(box.textContent); k++) await sleep(100);
	assert.match(box.textContent, /cable was disconnected/);
	away = 200000;	// longer than the whole wait
	find(box, "Continue").click();
	// the port in use: its error, not a cable to plug back in, and the wait not over
	await sleep(500);
	assert.match(box.textContent, /Failed to open serial port/, "why the cable didn't open");
	assert.doesNotMatch(box.textContent, /cable was disconnected/);
	assert.doesNotMatch(box.textContent, /did not enter update mode/);
	// the chooser canceled: what was wrong still is, and no word about the cancel
	find(box, "Continue").click();
	await sleep(500);
	assert.match(box.textContent, /Failed to open serial port/);
	assert.doesNotMatch(box.textContent, /cable was disconnected|No port selected/);
	find(box, "Continue").click();
	await sleep(1500);
	assert.doesNotMatch(box.textContent, /did not enter update mode/);
	assert.doesNotMatch(box.textContent, /cable was disconnected/);
	// the wait goes on: with the radio still off, the hint about silence comes after its own delay
	for (let k = 0; k < 120 && !/has not answered/.test(box.textContent); k++) await sleep(100);
	assert.match(box.textContent, /has not answered/);
	box.isConnected = false;
	await sleep(600);
});

// A cable that stalls while the page waits, even at the end of the wait, shows its own error with Continue, which opens
// the cable again; never "disconnected", never the end of the wait
test("both receivers: a cable that stalls during the wait is offered again with its error", { timeout: 40000 }, async (t) => {
	const two = json("radios.json").radios.find((x) => x.flash?.second && C.boards[x.flash.board]);
	const sim = await c7000Simulation(C, two.id, 7000, two);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 50, bootTime: 50, ...fakeC7000Options(two, json("flash-boards.json")) });
	t.after(() => r.stop());
	const realNow = Date.now;
	let away = 0;
	Date.now = () => realNow() + away;
	t.after(() => { Date.now = realNow; });
	let reopens = 0;
	const { state, routes } = route(two, { cableBanner: () => null, reopen: async () => {
		reopens++;
		r.stream.fault = null;
		return (state.c7.stream = r.stream);
	} });
	state.c7.stream = r.stream;
	state.c7.mainPrint = "x";
	const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
	state.firmware = { image, source: "a build", manifest: {}, second: { image } };
	state.c7.decision = { mode: "none" };
	const box = routes.iapBothView();
	box.isConnected = true;
	const find = (el, label) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c, label) : null)).find(Boolean));
	find(box, "Install").click();
	await sleep(0);
	answer("Install Anyway");
	await sleep(300);
	away = 200000;	// the wait is over by the time the stall is seen
	r.stream.fault = new Error("writes to the cable stalled");
	for (let k = 0; k < 50 && !find(box, "Continue"); k++) await sleep(100);
	assert.match(box.textContent, /writes to the cable stalled/);
	assert.doesNotMatch(box.textContent, /cable was disconnected|did not enter update mode/);
	find(box, "Continue").click();
	for (let k = 0; k < 120 && !/has not answered/.test(box.textContent); k++) await sleep(100);
	assert.equal(reopens, 1);
	assert.match(box.textContent, /has not answered/);
	box.isConnected = false;
	await sleep(600);
});

// The time the user spends on the question of which receiver's update mode the radio is in is not silence on the cable
test("both receivers: after the receiver question, the silence hint waits its full delay again", { timeout: 40000 }, async (t) => {
	const two = json("radios.json").radios.find((x) => x.flash?.second && C.boards[x.flash.board]);
	const sim = await c7000Simulation(C, two.id, 7000, two);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 50, bootTime: 50, ...fakeC7000Options(two, json("flash-boards.json")) });
	t.after(() => r.stop());
	const realNow = Date.now;
	let away = 0;
	Date.now = () => realNow() + away;
	t.after(() => { Date.now = realNow; });
	r.powerOn({ keys: true });
	await sleep(100);
	const { state, routes } = route(two, { cableBanner: () => null });
	state.c7.stream = r.stream;
	const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
	state.firmware = { image, source: "a build", manifest: {}, second: { image } };
	state.c7.decision = { mode: "none" };
	const box = routes.iapBothView();
	box.isConnected = true;
	const find = (el, label) => (el.tagName === "BUTTON" && el.textContent === label ? el : el.children?.map((c) => (c instanceof El ? find(c, label) : null)).find(Boolean));
	find(box, "Install").click();
	await sleep(0);
	answer("Install Anyway");
	const yes = /gd88/.test(two.id) ? "The Top Line Shows IAP_A" : "The Radio Is in Receiver A's Update Mode";
	for (let k = 0; k < 100 && !find(box, yes); k++) await sleep(100);
	assert.ok(find(box, yes), "the receiver question");
	away = 20000;	// the user reads the radio's screen
	r.powerOff();
	find(box, yes).click();
	await sleep(3000);
	assert.doesNotMatch(box.textContent, /has not answered/);
	box.isConnected = false;
	await sleep(600);
});

// The radio (sim: the radio simulated, the one with variants by default) on its stock firmware with this variant code;
// what the route shows and offers
async function stockRoute(t, { variant, sim: simRadio = stockRadio, radioData = simRadio, faults = {} } = {}) {
	const sim = await c7000Simulation(C, simRadio.id, 7000, simRadio);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), dataSize: 0x200000, speed: 200, romWindow: 50, bootTime: 50,
		usmart: simRadio.flash.stock_versions[0].slice(-3), variant, faults });
	t.after(() => r.stop());
	r.powerOn();
	await sleep(300);
	const rt = route(radioData, { stubImage: async () => stubImages(json("c7000-stub.json")).image });
	rt.state.c7.stream = r.stream;
	rt.state.fakeC7 = r;
	const seen = { shown: null, acts: [] };
	const parts = { show: (_, ...els) => { seen.shown = new El("div"); seen.shown.append(...els.flat().filter(Boolean)); },
		act: (...bs) => { seen.acts = bs.filter(Boolean); }, onLoaded: async () => {}, onUpdateMode: () => { seen.updateMode = true; }, onAgain: () => {} };
	return { r, rt, seen, parts };
}
const label = (b) => b.textContent;

test("stock console: the supported variant goes on to the stub load with no warning", async (t) => {
	assert.ok(stockRadio, "a radio with a stock console and variants in radios.json");
	const ok = stockRadio.variants.find((v) => v.level === "supported" && v.runs?.board === stockRadio.flash.board);
	const { r, rt, seen, parts } = await stockRoute(t, { variant: ok.code });
	await rt.routes.stockFound(parts);
	assert.match(seen.shown.textContent, new RegExp(`\\.${ok.code}\\.`), "the version as the radio filled it in");
	assert.doesNotMatch(seen.shown.textContent, /in development/i);
	assert.deepEqual(rt.state.variant, { version: rt.state.variant.version, code: ok.code, via: "console" });
	assert.ok(r.frames.every((f) => f.startsWith("read_addr(")), "nothing written yet");
	assert.ok(seen.acts.map(label).includes("Switch to Update Mode"));
});

test("stock console: a variant in development shows its notice and still offers the load", async (t) => {
	const dev = stockRadio.variants.find((v) => v.runs && v.level !== "supported");
	const { rt, seen, parts } = await stockRoute(t, { variant: dev.code });
	await rt.routes.stockFound(parts);
	assert.match(seen.shown.textContent, /in development/i);
	assert.ok(seen.shown.textContent.includes(dev.notice));
	assert.ok(seen.acts.map(label).includes("Switch to Update Mode"), "the stub load is offered");
});

test("stock console: a variant the image doesn't run stops before anything is written", async (t) => {
	// the same radio data with the variant listed without an image, and with another board's
	for (const runs of [undefined, { board: "elsewhere" }]) {
		const code = "D6T";
		const data = { ...stockRadio, variants: stockRadio.variants.map((v) => (v.code === code ? { code, name: v.name, ...(runs ? { runs, level: "supported" } : {}) } : v)) };
		const { r, rt, seen, parts } = await stockRoute(t, { variant: code, radioData: data });
		await rt.routes.stockFound(parts);
		assert.match(seen.shown.textContent, /Nothing was written/);
		assert.match(seen.shown.textContent, runs ? /needs the elsewhere firmware/ : /does not support yet/);
		assert.deepEqual(seen.acts.map(label), ["Search Again"]);
		assert.ok(r.frames.every((f) => f.startsWith("read_addr(")));
	}
});

test("stock console, backup task: a variant the image doesn't run still gets the backup, with a note that it is safe", async (t) => {
	const code = "D6T";
	const data = { ...stockRadio, variants: stockRadio.variants.map((v) => (v.code === code ? { code, name: v.name } : v)) };
	const { r, rt, seen, parts } = await stockRoute(t, { variant: code, radioData: data });
	rt.state.task = "backup";
	await rt.routes.stockFound(parts);
	assert.doesNotMatch(seen.shown.textContent, /Nothing was written/);
	assert.match(seen.shown.textContent, /A backup only reads the radio, so it is safe/);
	assert.ok(seen.acts.map(label).includes("Switch to Update Mode"), "the stub load is offered");
	assert.ok(r.frames.every((f) => f.startsWith("read_addr(")));
});

// The radio runs an older build: its version string where that build has it, and none where the proven builds do
function olderBuild(r) {
	const old = BUILDS.find((b) => !b.stub);
	for (const b of BUILDS.filter((x) => x.stub)) r.progmem.fill(0x20, b.at - FLASH_BASE - 16, b.at - FLASH_BASE + 32);
	r.progmem.set(new TextEncoder().encode(`909E.D6x.EARSAB.${old.name}\0`), old.at - FLASH_BASE - 8);
	r.usmart = old.name;
	r.build = old;
	return old;
}

test("stock console: a build without a proven stub load offers the try, then the two ways on without a backup", async (t) => {
	const { r, rt, seen, parts } = await stockRoute(t, { variant: "DBB" });
	olderBuild(r);
	await rt.routes.stockFound(parts);
	assert.match(seen.shown.textContent, /hasn't backed up a radio on this version/);
	assert.match(seen.shown.textContent, /Try the backup anyway/);
	assert.match(seen.shown.textContent, /Update the original firmware first/);
	assert.match(seen.shown.textContent, /Install without a backup/);
	assert.deepEqual(seen.acts.map(label), ["Try Backup Anyway", "Install Without Backup", "Search Again"]);
	seen.acts.find((b) => label(b) === "Install Without Backup").click();
	assert.ok(seen.updateMode);
	assert.ok(r.frames.every((f) => f.startsWith("read_addr(")));
});

test("stock console: the try on an untried build loads the stub and marks the session for the firmware offer", { timeout: 60000 }, async (t) => {
	const { r, rt, seen, parts } = await stockRoute(t, { variant: "DBB" });
	olderBuild(r);
	let loaded = 0;
	parts.onLoaded = async () => { loaded++; };
	await rt.routes.stockFound(parts);
	seen.acts.find((b) => label(b) === "Try Backup Anyway").click();
	await sleep(50);
	assert.match(seen.shown.textContent, /is new to this page/);
	seen.acts.find((b) => label(b) === "Switch to Update Mode").click();
	for (let i = 0; i < 400 && !loaded; i++) await sleep(50);
	assert.equal(loaded, 1);
	assert.equal(r.state, "stub");
	assert.deepEqual(rt.state.c7.stockUntried, { version: "909E.DBB.EARSAB.018" });
});

test("stock console: the try stops before any write when the command table isn't where the known builds keep it", { timeout: 30000 }, async (t) => {
	const { r, rt, seen, parts } = await stockRoute(t, { variant: "DBB" });
	olderBuild(r);
	r.cmdRec = 0x00012345;
	await rt.routes.stockFound(parts);
	seen.acts.find((b) => label(b) === "Try Backup Anyway").click();
	await sleep(50);
	seen.acts.find((b) => label(b) === "Switch to Update Mode").click();
	for (let i = 0; i < 200 && !/as expected on this version/.test(seen.shown.textContent); i++) await sleep(50);
	assert.match(seen.shown.textContent, /as expected on this version/);
	assert.match(seen.shown.textContent, /command table/);
	assert.ok(!seen.acts.map(label).includes("Try Backup Anyway"), "no second try offered");
	assert.ok(r.frames.every((f) => f.startsWith("read_addr(")), "nothing written, RAM included");
});

test("stock console: a build the page doesn't know still names its version, found in RAM", { timeout: 30000 }, async (t) => {
	const { r, rt, seen, parts } = await stockRoute(t, { variant: "D6T" });
	for (const b of BUILDS) r.progmem.fill(0x20, b.at - FLASH_BASE - 16, b.at - FLASH_BASE + 32);
	await rt.routes.stockFound(parts);
	assert.equal(rt.state.variant.code, "D6T");
	assert.match(seen.shown.textContent, /909E\.D6T\.EARSAB\.018/);
	assert.match(seen.shown.textContent, /in development/i);
	assert.deepEqual(seen.acts.map(label), ["Try Backup Anyway", "Install Without Backup", "Search Again"]);
	assert.ok(!r.events.includes("identify"), "the console was not silenced by an identify");
});

test("stock console: a build of a series whose console route is untraced offers no try, only update mode", { timeout: 30000 }, async (t) => {
	const untraced = BUILDS.find((b) => b.traced === false);
	const radioData = json("radios.json").radios.find((r) => r.flash.stock_console && r.flash.stock_versions.some((v) => v.endsWith(`.${untraced.name}`) && v.startsWith(untraced.series)));
	assert.ok(radioData, "a radio whose stock build is untraced");
	const { r, rt, seen, parts } = await stockRoute(t, { sim: radioData });
	await rt.routes.stockFound(parts);
	assert.match(seen.shown.textContent, new RegExp(`${untraced.series.replaceAll(".", "\\.")}\\.${untraced.name}`), "the build is named");
	assert.doesNotMatch(seen.shown.textContent, /Try the backup anyway|Update the original firmware first/);
	assert.deepEqual(seen.acts.map(label), ["Install Without Backup", "Search Again"]);
	// a build it doesn't know, on the same radio: no guess either
	for (const b of BUILDS) r.progmem.fill(0x20, b.at - FLASH_BASE - 16, b.at - FLASH_BASE + 32);
	await rt.routes.stockFound(parts);
	assert.deepEqual(seen.acts.map(label), ["Install Without Backup", "Search Again"]);
	assert.ok(r.frames.every((f) => f.startsWith("read_addr(")), "nothing written, RAM included");
});

test("identify only: the console is silent but the identify names the variant; no backup, two ways on", async (t) => {
	const { rt, seen, parts } = await stockRoute(t, { variant: "DBB" });
	rt.routes.stockIdentified(parts, "909E.D6T.EARSAB.018");
	assert.equal(rt.state.variant.code, "D6T");
	assert.equal(rt.state.variant.via, "identify");
	assert.match(seen.shown.textContent, /in development/i);
	assert.match(seen.shown.textContent, /Install without a backup/);
});

test("update mode: the picker holds the install until the user names the hardware or says they can't", () => {
	const { state, routes } = route(stockRadio);
	const go = new El("button");
	const box = routes.variantPicker((ok) => { go.disabled = !ok; });
	assert.equal(go.disabled, true);
	const buttons = [];
	const walk = (e) => { if (e.tagName === "BUTTON") buttons.push(e); (e.children || []).forEach((c) => c instanceof El && walk(c)); };
	walk(box);
	assert.equal(buttons.length, stockRadio.variants.length + 1);
	const dev = stockRadio.variants.find((v) => v.runs && v.level !== "supported");
	buttons.find((b) => b.textContent.startsWith(`${dev.code}:`)).click();
	assert.equal(go.disabled, false);
	assert.equal(state.variant.code, dev.code);
	assert.match(box.textContent, /in development/i);
	buttons.at(-1).click();
	assert.equal(go.disabled, false);
	assert.equal(state.variant.code, null);
	assert.match(box.textContent, /can't be checked/);
});

test("update mode: a pick changed to hardware the image doesn't run while the page listens writes nothing", async () => {
	// a variant listed without an image, so the pick is refused
	const radioData = { ...stockRadio, variants: [...stockRadio.variants, { code: "DZZ", name: "test hardware" }] };
	const { state, forwards, calls, routes } = route(radioData);
	state.firmware = { image: Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF), source: "test", manifest: {} };
	state.c7.decision = { mode: "none" };
	const box = routes.iapWriteView();
	box.isConnected = true;
	const buttons = [];
	const walk = (e) => { if (e.tagName === "BUTTON") buttons.push(e); (e.children || []).forEach((c) => c instanceof El && walk(c)); };
	walk(box);
	const ok = stockRadio.variants.find((v) => v.runs && v.level === "supported");
	buttons.find((b) => b.textContent.startsWith(`${ok.code}:`)).click();
	forwards.at(-1).click();
	await sleep(0);
	answer("Install Anyway");	// no codec: asked once more
	await sleep(10);
	assert.equal(calls.listen, 1);
	buttons.find((b) => b.textContent.startsWith("DZZ:")).click();
	calls.found();
	await sleep(50);
	assert.equal(calls.write, 0, "nothing written");
	assert.match(box.textContent, /Nothing was written/);
	box.isConnected = false;
});

test("update mode: an install without a codec says why there is none and how to add it, one with a codec says nothing", () => {
	const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
	const noVariants = { ...radio, variants: [] };
	const text = (decision) => {
		const { state, routes } = route(noVariants);
		state.firmware = { image, source: "test", manifest: {} };
		state.c7.decision = decision;
		return routes.iapWriteView().textContent;
	};
	const none = text({ mode: "none" });
	assert.match(none, /will not include the DMR voice codec/i);
	assert.match(none, /no supported manufacturer.s firmware file was selected/);
	assert.match(none, /FM will work, but DMR voice will not/);
	assert.match(none, /go back and select a supported manufacturer.s firmware file/);
	assert.doesNotMatch(none, /no way back/i, "a way back exists: it needs the stock file");
	assert.doesNotMatch(text({ mode: "keep" }), /will not include the DMR voice codec/i);
});

test("update mode: Install without a codec asks once more; Go Back returns to the check step, Install Anyway listens", async () => {
	const { state, forwards, calls, routes } = route({ ...radio, variants: [] });
	state.firmware = { image: Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF), source: "test", manifest: {} };
	state.c7.decision = { mode: "none" };
	state.step = 4;
	const box = routes.iapWriteView();
	box.isConnected = true;
	forwards.at(-1).click();
	await sleep(0);
	assert.match(dialog().textContent, /Install Without DMR Voice\?.*not be able to send or receive DMR voice calls.*Analog FM will work/);
	state.c7none = true;
	answer("Go Back and Add the Codec");
	await sleep(0);
	assert.equal(dialog(), null);
	assert.equal(state.step, 3);
	assert.equal(state.c7none, false, "the file picker shows again there");
	assert.equal(state.rendered, 1);
	assert.equal(calls.listen, 0, "not listening for the radio");
	forwards.at(-1).click();
	await sleep(0);
	answer("Install Anyway");
	await sleep(10);
	assert.equal(calls.listen, 1);
	box.isConnected = false;
	await sleep(300);
});

// After an installation that stopped, the page's loader still holds the power of a radio with a power latch, and its
// switch does nothing: each step that says to turn the radio off also says to take the battery out, or to disconnect a mobile radio's power
// cable, on those radios only
test("update mode steps and the silent radio: how to cut the power on every radio whose loader holds the power", () => {
	const { "flash.restart.battery": hint, "flash.restart.supply": supply } = JSON.parse(strings);
	const all = json("radios.json").radios.filter((r) => C.boards[r.flash?.board]);
	const holds = (r) => C.boards[r.flash.board].stub_board.latch !== 255;
	const mobile = (r) => r.kind === "mobile";
	assert.ok(all.some((r) => holds(r) && !mobile(r)) && all.some((r) => holds(r) && mobile(r)) && all.some((r) => !holds(r)));
	const said = (r, el) => {
		const [battery, cable] = [hint, supply].map((x) => el.textContent.split(x).length - 1);
		assert.deepEqual([battery, cable], [holds(r) && !mobile(r) ? 1 : 0, holds(r) && mobile(r) ? 1 : 0], r.id);
	};
	for (const r of all) {
		let shown = null;
		route(r).routes.nothing({ show: (state, ...parts) => { shown = h("div", {}, ...parts); }, act() {}, onAgain() {}, onPowerOn() {} });
		said(r, shown);
		if (!r.flash.update_mode) continue;
		const { state, routes } = route(r, { cableBanner: () => null });
		said(r, routes.iapRestoreView(backup(), null, () => {}));
		if (!r.flash.second) continue;
		// both receivers in one card: the hint once, with the first one's steps
		const image = Uint8Array.from({ length: 4096 }, (_, i) => (i * 7 + 1) & 0xFF);
		state.firmware = { image, source: "a build", manifest: {}, second: { image } };
		state.c7.decision = { mode: "none" };
		const box = routes.iapBothView();
		assert.match(box.textContent, /Receiver B/);
		said(r, box);
	}
	// the second receiver on its own: the first one's loader holds the power
	const two = all.find((r) => r.flash.second && holds(r));
	let shown = null;
	const second = { ...two, flash: { ...two.flash, board: two.flash.second.board, via: two.flash.board, second: null } };
	route(second).routes.nothing({ show: (state, ...parts) => { shown = h("div", {}, ...parts); }, act() {}, onAgain() {}, onPowerOn() {} });
	assert.ok(shown.textContent.includes(hint));
});

// A hardware variant in development: the sentence every radio shares, under the name of the radio picked, then what
// the board lists for that variant
test("variantWarning: the catalog's sentence names the radio picked, then the variant's notice", () => {
	const en = JSON.parse(strings);
	const vd = { kind: "dev", code: "X1", variant: { name: "Example hardware", level: "testing", notice: "FM works." } };
	const text = variantWarning(vd, "Example XR-1").textContent;
	const lead = en["flash.variant.dev_text"].replace("{radio}", "Example XR-1").replace("{variant}", "X1 (Example hardware)");
	assert.equal(text, `${lead} FM works.`);
	assert.equal(variantWarning({ ...vd, kind: "ok" }, "Example XR-1"), null);
});
