// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// c7000ui.js: two chips, restarts and a cable that goes away. Files run side by side, so the tests are spread over several

import { test } from "node:test";
import assert from "node:assert/strict";
import { El, c7ui, fb, radio, sleep, Stub, twoChip, twoChipHost, TWO, secondCard, twoChips, buttons, until,
	bothComplete } from "./c7000uihost.mjs";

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
