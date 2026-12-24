// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// c7000ui.js: two chips, the second chip's loader reached through the first. Files run side by side, so the tests are spread over several

import { test } from "node:test";
import assert from "node:assert/strict";
import { c7ui, c7, fb, radio, sleep, Stub, CABLE_UARTS, all, TWO, FIRST, SECOND, BOARDS, secondCard, ANSWER,
	twoChips, buttons, until } from "./c7000uihost.mjs";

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
