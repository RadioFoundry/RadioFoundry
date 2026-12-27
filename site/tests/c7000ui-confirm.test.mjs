// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// c7000ui.js: two chips, both asked before a restart. Files run side by side, so the tests are spread over several

import { test } from "node:test";
import assert from "node:assert/strict";
import { fakeC7000Options } from "../static/js/flasher/fakec7000.js";
import { El, c7ui, json, fb, radio, Stub, twoChip, installImage, twoChipHost, TWO, BOARDS, secondCard, twoChips,
	buttons, until, bothComplete, FakeC7000, c7000Simulation, stubImage } from "./c7000uihost.mjs";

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

// The backup reads what each board's profile names and nothing else: a data memory the radio has, inside its size
test("the factory calibration is saved from where each board keeps it, by itself, with the whole data memory and blank", async (t) => {
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	t.after(() => { URL.createObjectURL = made; });
	globalThis.location ??= { origin: "http://localhost" };
	for (const [id, lay] of Object.entries(fb.c7000.boards)) for (const [whole, blank] of [[false, false], [true, false], [false, true]]) {
		if (whole && lay.data_flash === false) continue;	// 256 MB
		const { state, session } = twoChipHost();
		c7ui.writeView();
		state.chain = null;
		state.task = "update";
		state.updateBackup = true;
		state.radio = { ...radio, id, flash: { ...radio.flash, board: id, second: undefined }, backup: { ...radio.backup, spi_size: 0x200000 } };
		state.c7 = { ...session(), analysis: null, decision: null, rfoundry: { git: "t" } };
		state.c7want = { progmem: false, cal: true, q128: whole };
		state.data.site = { git: "t" };
		const cal = lay.calibration, reads = [];
		const at = cal.data ?? cal.nand ?? 0x7C000;
		const mem = (m, a) => {		// one 4 KB sector as the radio holds it
			const d = new Uint8Array(0x1000).fill(0xFF);
			if (!blank && a === at && m === (cal.nand === undefined ? "q128" : "nand") || (!blank && m === "progmem" && a === cal.progmem)) {
				d.fill(0x33);
				if (cal.magic) d.set(new TextEncoder().encode(cal.magic));
				if (cal.page_id !== undefined) d[0xFFF] = cal.page_id;
			}
			return d;
		};
		Object.assign(state.c7.stub, { size: { q128: 0x200000 }, sums: async () => ({}), committed: async () => true, attach: async () => ({}), drain: async () => true,
			dump: async (m, a, b) => {
				assert.ok(a >= 0 && a < b && b <= (m === "q128" ? 0x200000 : m === "nand" ? 0x10000000 : lay.progmem_size), `${id}: a read of ${m} from ${a} to ${b}`);
				assert.equal(m === "nand", m !== "progmem" && lay.data_flash === false, `${id}: a read of ${m}`);
				if (b - a !== lay.slot[1] - lay.slot[0]) reads.push([m, a, b]);	// the codec slot is read every time
				const out = new Uint8Array(b - a);
				for (let o = 0; o < b - a; o += 0x1000) out.set(mem(m, a + o), o);
				return out;
			} });
		const forwards = [];
		state.forward = (b) => forwards.push(b);
		const box = c7ui.checkView();
		[forwards.at(-1)].flat()[0].click();
		await until(() => `${id}: ${box.textContent}`, () => (/Reading stopped/.test(box.textContent) || state.c7.calCopies) && !state.c7.reading);
		assert.doesNotMatch(box.textContent, /Reading stopped/, id);
		assert.equal(state.c7.calFound, !blank, `${id}: found`);
		if (cal.nand === undefined) assert.deepEqual(reads, [["q128", ...(whole ? [0, 0x200000] : cal.area ? [0, cal.area] : [at, at + 0x1000])]], id);
		if (blank) {	// said, and a sector of its own is saved as it is
			assert.match(box.textContent, /not found at the expected location/, id);
			assert.equal(state.c7.calCopies.length, cal.area ? 0 : cal.nand === undefined ? 1 : 2, id);
			continue;
		}
		assert.ok(state.c7.backupSaved, `${id}: the calibration is in a backup file`);
		assert.equal(state.c7.calCopies.length, cal.nand === undefined ? 1 : 2, id);
		assert.equal(state.c7.calCopies[0].addr, at, id);
		assert.ok(state.c7.calCopies.every((p) => p.data.length === 0x1000 && p.data[0x100] === 0x33), `${id}: the calibration's own bytes`);
	}
});

// A first install's backup through the real loader code, on a simulated radio with the board's own memories
const alone = json("radios.json").radios.filter((r) => fb.c7000.boards[r.id]?.calibration.data !== undefined);
for (const card of alone) for (const broken of [false, true]) test(`first install, ${card.id}: ${broken ? "a calibration that can't be read stops it before any write" : "the calibration's sector is in the backup, and nothing is written"}`, async (t) => {
	const made = URL.createObjectURL;
	URL.createObjectURL = () => "blob:test";
	t.after(() => { URL.createObjectURL = made; });
	globalThis.location ??= { origin: "http://localhost" };
	globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
	const lay = fb.c7000.boards[card.id], at = lay.calibration.data;
	const sim = await c7000Simulation(fb.c7000, card.id, 7000, card);
	const r = new FakeC7000({ ...fakeC7000Options(card, fb), progmem: sim.progmem.slice(), speed: 2000, romWindow: 400, bootTime: 200 });
	t.after(() => { r.powerOff(); r.stop(); });
	setTimeout(() => r.powerOn(), 20);
	const st = new Stub(r.stream, { log() {} });
	await st.waitForRom(5000);
	await st.loadThroughRom(c7ui.stubFor(fb.c7000, card.id, stubImage.image), stubImage.load);
	await st.configure({ ...lay.stub_board, protect: lay.protect || [], rom_entry: lay.rom_entry }, c7ui.ledFor(fb.c7000, card.id));
	Object.assign(st.size, { progmem: lay.progmem_size, q128: card.backup.spi_size });	// as the connect step sets them
	const progmem = r.progmem.slice(), data = r.q128.slice();
	if (broken) {
		const dump = st.dump.bind(st);
		st.dump = (mem, a, ...rest) => (mem === "q128" ? Promise.reject(new Error("no clean read after 7 tries")) : dump(mem, a, ...rest));
	}
	const forwards = [];
	const state = { radio: card, task: "install", step: 3, forward: (b) => forwards.push(b), data: { fb, radios: [card], site: { git: "t" } }, fakeC7: r,
		firmware: { image: new Uint8Array(8192), source: "t", manifest: { version: "t" } } };
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, render() {}, next() {}, back() {}, flashStarted: () => 0, flashFinished() {},
		flashMark() {}, noteReadout: async () => {}, errorText: (e) => e.message, stepName: () => "check" });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: r.stream, stub: st, how: "rom", replaced: false, rfoundry: null };
	const box = c7ui.checkView();
	[forwards.at(-1)].flat()[0].click();
	const c = state.c7;
	await until(() => box.textContent, () => !c.reading && (/Reading stopped/.test(box.textContent) || c.analysis), 60000);
	assert.equal(/Reading stopped: no clean read/.test(box.textContent), broken, box.textContent);
	assert.ok(!/NAND/.test(box.textContent), box.textContent);
	assert.deepEqual(buttons(forwards).includes("Continue"), false, "nothing goes on by itself");
	if (broken) assert.ok(!c.analysis && !c.backupSaved);
	else assert.deepEqual([c.calFound, c.calCopies.map((p) => [p.what, p.addr]), Buffer.compare(c.calCopies[0].data, data.subarray(at, at + 0x1000))],
		[true, [["c7000-calibration", at]], 0]);
	assert.equal(r.writes || 0, 0);
	assert.ok(Buffer.compare(r.progmem, progmem) === 0 && Buffer.compare(r.q128, data) === 0, "the radio is as it was");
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
