// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 flasher modules: LZ4 and the codec slot against stubtool.py and hrc7000_codec.py (fixtures from
// site/tests/fixtures.py), and the stub protocol end to end against the simulated radio (fakec7000.js): the boot-ROM
// load, entry from RadioFoundry, reads with damaged frames, writes of changed sectors only, the reset back into the firmware.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { crc32, equal, sha256, sleep } from "../static/js/flasher/bytes.js";
import { decodeBlock, encodeBlock } from "../static/js/flasher/lz4.js";
import { CABLE_UARTS, Stub, clockLimits, clockGrain, clockMhz, stubImages, StubError, DONE_LED, univFits, univLayout, univForBoard, romSignOffs, RX2_F, BRIDGE_EXIT, keepWriting, UncommittedError, refusal, isTransport, FrameError, BADOP } from "../static/js/flasher/stub.js";
import { CableError, Link, probe } from "../static/js/flasher/link.js";
import * as c7 from "../static/js/flasher/c7000.js";
import { FakeC7000, c7000Simulation, fakeC7000Options } from "../static/js/flasher/fakec7000.js";
import { stockVersion } from "../static/js/flasher/usmart.js";
import { openVendorFile, whyNot, analysisCandidate } from "../static/js/flasher/vendorfile.js";
import { vendorBundle, hasC7Backup, backupChoices, ledFor, stubFor } from "../static/js/flasher/c7000ui.js";
import * as explain from "../static/js/flasher/explain.js";
import * as crumbs from "../static/js/flasher/trail.js";
import * as diag from "../static/js/diag.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const bin = (n) => new Uint8Array(readFileSync(join(DIR, n)));
const C = json("flash-boards.json").c7000;
const stubs = stubImages(json("c7000-stub.json"));
const quiet = () => {};

test("the GD-88's stub images are patched as stubtool patches them: LEDs, UART, latch and key", () => {
	for (const id of ["gd88", "gd88b"]) {
		assert.ok(C.boards[id].stub_board.pair, `${id}: a SoC of a radio with two`);
		assert.ok(equal(stubFor(C, id, stubs.image), bin(`c7000_stub_${id}.bin`)), id);
	}
	assert.deepEqual(ledFor(C, "gd88"), { red: 255, green: 255 });
	assert.deepEqual(ledFor(C, "gd88b"), { red: 16, green: 49 });
	assert.equal(C.boards.gd88b.stub_board.uart, 0x14090000);
	assert.deepEqual(C.boards.gd88b.stub_board.bridge, { uart: 0x14090000, mux: [0x11000034, 0x6000] });
	for (const id of ["dm32", "dm1801pro", "db25d"]) assert.ok(!C.boards[id].stub_board.pair, id);
});

test("the universal stub decodes to its SHA-256 and fits every way in", async () => {
	assert.equal(await sha256(stubs.image), stubs.sha);
	assert.equal(stubs.load, 0x10000);
	assert.deepEqual(univLayout(stubs.image), [stubs.run, stubs.end]);
	assert.equal(stubs.run, 0x30000);
	// The stub feeds the watchdog in its wait and read loops; RadioFoundry leaves it running (docs/spec/watchdog.md 3.2): the
	// feed value 0x55AADD22 is in the image
	assert.ok(Buffer.from(stubs.image).includes(Buffer.from([0x22, 0xDD, 0xAA, 0x55])), "the stub feeds the watchdog");
	// boot ROM / BL2, RadioFoundry on the DM-32UV and DM-1801 Pro, the DB25-D with and without DMR, a factory DB25-D's console
	for (const [load, win] of [[0x10000, null], [0x17000, [0x17000, 0x18000]], [0x1D000, [0x1D000, 0x12000]], [0x30000, [0x30000, 0x20000]], [0x54000, null]])
		univFits(stubs.image, load, win);
	assert.throws(() => univFits(stubs.image, 0x30800), StubError);		// overlaps its run copy
	assert.throws(() => univFits(stubs.image, 0x57000), StubError);		// past the end of SRAM
	assert.throws(() => univFits(stubs.image, 0x1D000, [0x1D000, 0x1000]), StubError);
	assert.throws(() => univFits(new Uint8Array(4096), 0x10000), StubError);
});

test("LZ4: stubtool's block decodes, and our encoder round-trips", () => {
	const plain = bin("lz4_plain.bin");
	assert.ok(equal(decodeBlock(bin("lz4_block.bin"), plain.length), plain));
	assert.ok(equal(decodeBlock(encodeBlock(plain), plain.length), plain));
	assert.throws(() => decodeBlock(bin("lz4_block.bin").subarray(0, 100), plain.length));
});

test("codec located wherever the stock firmware put it, slot as hrc7000_codec builds it", async () => {
	const fx = json("c7000.json");
	const c = { ...C, profiles: [fx.profile] };
	const progmem = bin("c7000_progmem.bin");
	const found = await c7.locateCodec(progmem, c, "dm1801pro");
	assert.equal(found.codeAddr, fx.found.code);
	assert.equal(found.tablesAddr, fx.found.tables);
	assert.equal(await c7.locateCodec(progmem, c, "dm32"), null);
	const image = bin("c7000_image.bin"), merged = bin("c7000_merged.bin");
	const [start, data] = c7.target(c, "dm1801pro", image, c7.slotBytes(c, "dm1801pro", found));
	assert.equal(start, 0xC000);
	assert.ok(equal(data.subarray(0, merged.length), merged), "image, padding and slot match hrc7000_codec.merge()");
	assert.ok(data.subarray(merged.length).every((b) => b === 0xFF), "the slot's tail is erased");
	const slot = merged.subarray(C.boards.dm1801pro.slot[0] - C.app_start);
	const ps = await c7.parseSlot(c, "dm1801pro", slot);
	assert.equal(ps.tag, 49);
	assert.equal(ps.name, "synthetic");
	const broken = slot.slice();
	broken[500] ^= 1;
	assert.equal(await c7.parseSlot(c, "dm1801pro", broken), null);
	assert.equal(await c7.parseSlot(c, "dm32", slot), null, "another radio's RAM windows");
	assert.throws(() => c7.target(c, "dm1801pro", new Uint8Array(0xE0000).fill(1)), c7.CodecError);
});

test("#sim=<board>: every C7 stub radio's fake comes from its data", async () => {
	const FB = json("flash-boards.json");
	const radios = json("radios.json").radios.filter((r) => r.flash.backend === "c7000-stub");
	assert.ok(radios.length > 0);
	for (const r of radios) {
		const o = fakeC7000Options(r, FB);
		assert.ok(FB.boards[r.id].debuglink_names.includes(o.board), r.id);
		assert.equal(o.codecId, FB.boards[r.id].codec.id, r.id);
		const sim = await c7000Simulation(C, r.id, 7000, r);
		const fs = r.flash.bl2;
		const head = [...sim.progmem.subarray(C.app_start, C.app_start + 4)].map((x) => x.toString(16).padStart(2, "0")).join("");
		if (fs) assert.equal(head, fs.head, `${r.id}: the stock application starts as the vendor loader checks`);
		// a stock console's version string is where the console's build check reads it
		if (r.flash.stock_console) {
			assert.equal(o.usmart, r.flash.stock_versions[0].slice(-3), r.id);
			assert.equal(stockVersion(sim.progmem)?.slice(-3), o.usmart, r.id);
		} else assert.equal(o.usmart, null, r.id);
	}
});

test("a second receiver (a board part_of another) is its radio's flash.second, reached through the radio", () => {
	const radios = json("radios.json").radios;
	const FB = json("flash-boards.json");
	const withSecond = radios.filter((r) => r.flash.second);
	assert.ok(withSecond.length > 0);
	for (const r of withSecond) {
		const s = r.flash.second;
		assert.ok(!radios.some((x) => x.id === s.board), `${s.board} is not listed as a radio`);
		assert.ok(FB.boards[s.board], `${s.board}: its own image and codec data`);
		assert.ok(C.boards[s.board].stub_board.bridge?.uart, `${s.board}: the stub goes through the radio`);
		assert.ok(s.bootloader.length > 0 && s.bootloader.join() !== r.flash.bootloader.join(), `${s.board}: its own update-mode steps`);
		// its image is built with the radio's, from its own board's switches (app.js requestBuild)
		assert.deepEqual(Object.keys(s.config).sort(), Object.keys(r.config).sort(), `${s.board}: its switches for every variant`);
		assert.ok(Object.values(s.config).every((on) => s.required.every((n) => on.includes(n))), `${s.board}: what it requires is on`);
	}
});

async function radio(firmware = "stock", opts = {}) {
	const sim = await c7000Simulation(C, "dm1801pro");
	const r = new FakeC7000({ progmem: sim.progmem.slice(), dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200, ...opts });
	if (firmware !== "stock") {
		const rfoundry = sim.progmem.slice(0x30000, 0x70000);
		rfoundry.set(new TextEncoder().encode("RadioFoundry"), 0x1000);
		r.progmem.set(rfoundry, 0xC000);
		r.progmem.set(c7.slotBytes(sim.c, "dm1801pro", await c7.locateCodec(sim.progmem, sim.c, "dm1801pro")), 0xE8000);
		r.stubEntry = firmware === "rfoundry";
	}
	return { sim, r };
}

// The first SoC's stub, from RadioFoundry, configured for its own board
async function mainStub(r) {
	r.powerOn();
	await sleep(800);
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	await s.configure(C.boards.gd88.stub_board, ledFor(C, "gd88"));
	return s;
}

test("GD-88 receiver B: the first SoC's stub passes the cable to B, whose BL2 takes the stub", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88", clock: 36e6 });	// the UARTs make 112500, not 115200
	t.after(() => r.stop());
	const main = await mainStub(r);
	const bridge = C.boards.gd88b.stub_board.bridge;
	await main.passTo(bridge);
	assert.equal(r.ram.get(bridge.mux[0]) & bridge.mux[1], bridge.mux[1], "the UART's pins routed first");
	assert.equal(r.stream.baud, 112500, "the cable at the UARTs' rate while it passes");
	assert.equal(r.stream.pace, 108000, "fed under the UARTs' rate, whatever rate the cable's driver really took");
	const s = new Stub(r.stream, { log: quiet });
	await s.waitForRom(3000);
	const image = stubFor(C, "gd88b", stubs.image);
	await s.loadThroughRom(image, stubs.load);
	assert.ok(r.events.includes("BL2 (second SoC)") && r.state === "stub" && r.passUp);
	assert.ok(equal(r.loaded.subarray(0, image.length), image), "B got the patched image");
	await s.configure(C.boards.gd88b.stub_board, ledFor(C, "gd88b"));
	assert.equal(r.stubCfg.board, C.boards.gd88b.stub_board.id, "the gd88b profile reached B's stub");
	// B's stub restarts B only; the exit sequence gives the cable back to A's stub, configured as it was
	await s.resetChip();
	// a Stub of its own ends the pass (the page's endPass after a reload of the session): the home rate is the stream's
	assert.ok(await new Stub(r.stream, { log: quiet }).passExit(), "A's stub answers 05 1, then HELLO");
	assert.equal(r.stream.baud, 115200, "the cable's own rate again after PASS");
	assert.equal(r.stream.passHome, null);
	assert.equal(r.stream.pace, 0, "no pacing after PASS");
	assert.ok(!r.passUp && r.state === "stub" && r.stubCfg.board === C.boards.gd88.stub_board.id);
	await main.resetChip();
	await sleep(800);
	assert.equal((await probe(new Link(r.stream, { timeout: 1000 })))?.board, "GD-88", "A's RadioFoundry answers again");
});

// Samples of a clock of mhz through a computer and cable with these delays (ms): out(i) before the request reaches the
// radio, back(i) before the page has the reply
const samples = (mhz, n, out, back, t0 = 5000) => {
	const at = [];
	for (let i = 0, t = 0; i < n; i++) {
		const s = t, there = s + out(i), r = there + back(i);
		at.push({ s, r, v: (0x10000 - Math.floor((t0 + there) * mhz * 1000)) >>> 0 });
		t = r + 30;
	}
	return at;
};

test("the radio's clock: a late request never gives a wrong one", () => {
	for (const mhz of [24, 36, 84]) {
		assert.equal(clockMhz(samples(mhz, 12, () => 1, () => 16)), mhz, "a cable that holds every reply 16 ms");
		for (const k of [0, 5, 11]) {
			const got = clockMhz(samples(mhz, 12, (i) => (i === k ? 18 : 1), () => 3));
			assert.ok(got === mhz || got === null, `request ${k} of 12 was 17 ms late: ${got}, not ${mhz}`);
		}
		assert.equal(clockMhz(samples(mhz, 24, (i) => (i === 0 ? 18 : 1), () => 3)), mhz, "the first request late: found with more samples");
		// every request late by another amount: no answer, or the right one
		let seed = 7;
		const rnd = () => (seed = (seed * 48271) % 2147483647) / 2147483647;
		for (let run = 0; run < 200; run++) {
			const got = clockMhz(samples(mhz, 8 + (run % 40), () => 1 + 40 * rnd(), () => 1 + 40 * rnd()));
			assert.ok(got === mhz || got === null, `run ${run}: ${got}, not ${mhz}`);
		}
	}
	assert.equal(clockMhz(samples(36, 3, () => 1, () => 3)), null, "too few samples");
});

test("GD-88 receiver B with requests held up by the computer: the right cable rate, measured for every pass", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88", clock: 36e6 });
	t.after(() => r.stop());
	const main = await mainStub(r);
	const write = r.stream.write.bind(r.stream);
	let n = 0;
	r.stream.write = async (d) => {	// one request in five leaves 17 ms late, the first one included
		if (n++ % 5 === 0) await sleep(17);
		return write(d);
	};
	const bridge = C.boards.gd88b.stub_board.bridge;
	// a clock measured wrong before: the next pass measures again, and the loader gets the right one
	main.uartHz = 34e6;
	const configs = r.configs.length;
	await main.passTo(bridge);
	assert.equal(r.stream.baud, 112500);
	assert.equal(main.uartHz, 36e6);
	assert.equal(r.configs.length, configs + 1, "the loader configured again");
	assert.equal(new DataView(r.configs.at(-1).slice().buffer).getUint32(0), 36e6);
	assert.ok(await main.passExit());
	assert.equal(r.stream.baud, 115200);
});

// Firefox steps its clock coarsely when set to resist fingerprinting
test("the radio's clock, measured with a coarse computer clock", async (t) => {
	const now = performance.now.bind(performance);
	t.after(() => { delete performance.now; });
	assert.equal(clockGrain(), 1, "an ordinary clock");
	for (const [step, mhz] of [[16.67, 36], [100, 36], [100, 24]]) {
		// each step's end moves about within the step, as Firefox does it
		const edge = (k) => ((k * 7919) % 97) / 97;
		performance.now = () => { const k = Math.floor(now() / step); return step * (k + (now() / step - k >= edge(k) ? 1 : 0)); };
		const s = new Stub({ clear() {} }, { log: quiet });
		s.peek = async () => { await sleep(1); const v = (-Math.floor(now() * mhz * 1000)) >>> 0; await sleep(2); return new Uint8Array(Uint32Array.of(v).buffer); };
		assert.equal(await s.timerHz(), mhz * 1e6, `${step} ms steps`);
	}
});

test("a request whose header arrived damaged is sent again, never taken for a refusal", async (t) => {
	const { r } = await radio("rfoundry");
	t.after(() => r.stop());
	const s = await mainStub(r), write = r.stream.write.bind(r.stream), lines = [];
	s.log = (l) => lines.push(l);
	const answer = (status) => r.reply(status, new Uint8Array(0));
	let hurt = [];
	r.stream.write = async (d) => (hurt.length ? answer(hurt.shift()) : write(d));
	const sector = new Uint8Array(4096).fill(0x33);
	hurt = [0x0E, 0x0B];
	assert.equal((await s.peek(s.v6.run, 4)).length, 4);
	assert.match(lines.join(), /damaged request header, again \(1 of/);
	assert.match(lines.join(), /did not know the request, again \(2 of/);
	hurt = [0x0E, 0x0B];		// the streamed read, whose request goes out on its own
	assert.equal((await s.dump("progmem", 0xC000, 0xD000)).length, 4096);
	hurt = [0x0E];
	await s.request(0x0E, new Uint8Array([...new Uint8Array(4), 1, 0, 0, 0, 0xD0, 0, ...sector])).catch((e) => assert.equal(e.status, 0x0F));	// got through
	hurt = Array(20).fill(0x0B);	// within the limit only: a loader that keeps refusing is a refusal
	await assert.rejects(s.peek(0, 4), (e) => e.status === 0x0B && hurt.length === 20 - 1 - s.retries);
	hurt = Array(20).fill(0x0E);
	await assert.rejects(s.peek(0, 4), (e) => e.transport === true && hurt.length === 20 - 1 - s.retries);
});

test("a clock that can't be measured is an error, never a guess", async (t) => {
	const { r } = await radio("rfoundry");
	t.after(() => r.stop());
	r.powerOn();
	await sleep(800);
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	const most = clockLimits.most;
	t.after(() => { clockLimits.most = most; });
	clockLimits.most = 400;
	s.peek = async () => { await sleep(5 + 60 * Math.random()); return crypto.getRandomValues(new Uint8Array(4)); };
	await assert.rejects(s.timerHz(), /clock could not be measured/);
	await assert.rejects(s.configure(C.boards.dm1801pro.stub_board), /clock could not be measured/);
	assert.equal(s.configured, null, "nothing configured from a guess");
});

test("GD-88 receiver B: a load that broke off after B took the answer goes in at the next try, without a greeting", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88", clock: 36e6 });
	t.after(() => r.stop());
	const main = await mainStub(r);
	const bridge = C.boards.gd88b.stub_board.bridge, image = stubFor(C, "gd88b", stubs.image);
	assert.equal(await main.listensOn(), CABLE_UARTS[1], "the first SoC's loader");
	await main.passTo(bridge);
	let s = new Stub(r.stream, { log: quiet });
	assert.equal(await s.tookAnswer(image, stubs.load), false, "B's BL2 before the answer: no block is taken");
	await main.passExit();
	await main.passTo(bridge);
	await s.waitForRom(3000);
	await r.stream.write(new Uint8Array([0x02, 0x14, 0x00, 0x03]));	// the answer, then nothing more
	await sleep(50);
	assert.equal(r.state, "romload");
	assert.ok(await main.passExit());
	await main.passTo(bridge);
	s = new Stub(r.stream, { log: quiet });
	await assert.rejects(s.waitForRom(500), /did not answer/, "it greets no more");
	assert.equal(await s.attach(), null);
	assert.equal(await s.tookAnswer(image, stubs.load), true);
	await s.loadThroughRom(image, stubs.load, () => {}, { answered: true });
	assert.ok(equal(r.loaded.subarray(0, image.length), image), "the whole loader, block 0 once");
	assert.equal(await s.listensOn(), C.boards.gd88b.stub_board.uart, "it runs on B");
});

test("PASS ends on the exit sequence alone, with quiet around it", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88" });
	t.after(() => r.stop());
	const main = await mainStub(r);
	await main.passTo(C.boards.gd88b.stub_board.bridge);
	const s = new Stub(r.stream, { log: quiet });
	await s.waitForRom(3000);
	await s.loadThroughRom(stubFor(C, "gd88b", stubs.image), stubs.load);
	// the 4 bytes with more after them, or right after other bytes, are not the exit sequence
	const write = r.stream.write.bind(r.stream);
	await sleep(10);
	await write(new Uint8Array([...BRIDGE_EXIT, 0x00]));
	await sleep(10);
	await write(new Uint8Array([0x00]));
	await write(new Uint8Array(BRIDGE_EXIT));
	await write(new Uint8Array([0x00]));
	await sleep(20);
	assert.ok(!r.events.includes("pass exit") && r.passUp, "no exit: the bytes were not a burst of their own");
	// the page's exit: one write of exactly those bytes, quiet before and after
	const wire = [];
	r.stream.write = async (d) => (wire.push([performance.now(), d.slice()]), write(d));
	await sleep(10);
	const t0 = performance.now();
	await s.bridgeExit();
	const t1 = performance.now();
	assert.equal(wire.length, 1);
	assert.deepEqual([...wire[0][1]], [0x7E, 0xE7, 0x81, 0x18]);
	assert.ok(wire[0][0] - t0 >= 5 && t1 - wire[0][0] >= 5, "at least 5 ms of quiet on each side");
	assert.ok(r.events.includes("pass exit") && !r.passUp, "A's stub has the cable again");
});

test("GD-88 receiver B without RadioFoundry: the pass reaches nothing; a stub without PASS refuses it", async (t) => {
	const { r } = await radio("rfoundry", { rx2: { stock: true }, board: "GD-88" });
	t.after(() => r.stop());
	const flags = await (async () => {
		r.powerOn();
		await sleep(800);
		return Stub.secondState(new Link(r.stream, { timeout: 1000 }));
	})();
	assert.ok(flags & RX2_F.present && !(flags & RX2_F.up), "present, not up: the page offers update mode (IAP_B)");
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	await s.configure(C.boards.gd88.stub_board, ledFor(C, "gd88"));
	await s.passTo(C.boards.gd88b.stub_board.bridge);
	await assert.rejects(new Stub(r.stream, { log: quiet }).waitForRom(600));
	assert.ok(!r.events.includes("BL2 (second SoC)"));
	assert.ok(await s.passExit(), "A's stub still takes the cable back");
	const old = await radio("rfoundry", { rx2: true, board: "GD-88", stubPass: false });
	t.after(() => old.r.stop());
	const m = await mainStub(old.r);
	await assert.rejects(m.passTo(C.boards.gd88b.stub_board.bridge), /older/);
	assert.ok(!m.passing && old.r.state === "stub", "refused: A's stub still answers");
});

test("firmware flashed before the project was renamed is still recognized as RadioFoundry", async () => {
	const sim = await c7000Simulation(C, "dm1801pro");
	const image = sim.progmem.slice();
	image.set(new TextEncoder().encode("OpenDigitalRadio"), C.app_start + 0x1000);
	assert.equal((await c7.analyze(image, sim.c, "dm1801pro")).firmware, "rfoundry");
});

test("a sector record that belongs to another sector is caught by the radio's checksums and read again", async (t) => {
	const { sim, r } = await radio("stock", { faults: { misplace: [0x41000, 0x9F000] } });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	const got = await s.dump("progmem", 0x40000, 0xA0000);
	assert.ok(equal(got, sim.progmem.subarray(0x40000, 0xA0000)), "the read matches the radio");
	assert.equal(r.faults.misplace.length, 0, "both bad records were sent");
	assert.ok(s.retried >= 2, "the two sectors were read again");
});

test("boot ROM load through a cable that echoes what it sends: the echo is dropped and the load goes on", async (t) => {
	const { r } = await radio("stock", { faults: { romEcho: true } });
	t.after(() => r.stop());
	const lines = [];
	const s = new Stub(r.stream, { log: (l) => lines.push(l) });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	assert.equal(r.state, "stub");
	assert.ok(s.echo, "the echo was seen");
	assert.ok(lines.some((l) => /echoes/.test(l)), "and logged once");
	assert.equal(lines.filter((l) => /echoes what/.test(l)).length, 1);
});

test("boot ROM acks with bit 7 set (a UART 5 % fast) are taken, and logged once", async (t) => {
	const { r } = await radio("stock", { faults: { romAckHigh: true } });
	t.after(() => r.stop());
	const lines = [];
	const s = new Stub(r.stream, { log: (l) => lines.push(l) });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	assert.equal(r.state, "stub");
	assert.ok(s.acksHigh > 1);
	assert.equal(lines.filter((l) => /runs fast/.test(l)).length, 1);
});

test("boot ROM load answered with something else: the error has the bytes, the cable and the way out", async (t) => {
	const { r } = await radio("stock", { faults: { romNak: true } });
	t.after(() => r.stop());
	const lines = [];
	const s = new Stub(r.stream, { log: (l) => lines.push(l), cable: "CH340" });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await assert.rejects(s.loadThroughRom(stubs.image, stubs.load), (e) => {
		assert.ok(e instanceof StubError);
		assert.match(e.message, /stub block 0 was not acknowledged \(received 02 0a 00 03\)/);
		assert.match(e.message, /CH340 programming cable/);
		assert.match(e.message, /chips: FTDI, CP210x or PL2303/);
		assert.match(e.message, /slow cable mode/, "the first way out: the slow cable mode");
		return true;
	});
	// once the slow cable mode failed too, the factory update mode
	const after = new Stub(r.stream, { cable: "CH340" });
	after.repeated = true;
	assert.match(after.romError("stub block 0 was not acknowledged", null).message, /factory update mode/);
	assert.ok(lines.some((l) => /not acknowledged \(received 02 0a 00 03\), sending it again/.test(l)), "each try logged with its bytes");
	// an FTDI cable that failed isn't told to try an FTDI cable
	const ftdi = new Stub(r.stream, { cable: "FTDI" }).romError("stub block 0 was not acknowledged", null);
	assert.match(ftdi.message, /FTDI programming cable.*chips: CP210x or PL2303,/);
});

// Simulated time for tests that depend on tens of ms: a busy computer can pause this process for longer than that. The
// clock moves 1 ms per turn of the event loop. FakeC7000 works out its reply delays from performance.now(), which stays
// real; they are microseconds here
const simulateTime = (t) => t.mock.timers.enable({ apis: ["setTimeout", "Date"] });
async function simulated(t, wait) {
	let running = true;
	const result = wait().finally(() => { running = false; });
	result.catch(() => {});	// the caller gets the rejection, once the loop has ended
	for (let ms = 0; running; ms++) {
		assert.ok(ms < 20000, "still waiting after 20 s of simulated time");
		await new Promise(setImmediate);
		t.mock.timers.tick(1);
	}
	return result;
}

test("slow cable: the answer to the greeting comes too late, the ROM says so, and the error offers the slow cable mode", async (t) => {
	const { r } = await radio("stock", { romWindow: 40, faults: { slowCable: 60 } });
	t.after(() => r.stop());
	simulateTime(t);
	const s = new Stub(r.stream, { log: quiet, cable: "FTDI" });
	setTimeout(() => r.powerOn(), 50);
	await simulated(t, () => s.waitForRom(5000));
	await assert.rejects(simulated(t, () => s.loadThroughRom(stubs.image, stubs.load)), (e) => {
		assert.equal(e.code, "rom-late");
		assert.match(e.message, /stopped waiting before the page's answer reached it \(received 00 10 00 03\)/);
		assert.match(e.message, /slow cable mode/);
		return true;
	});
	assert.notEqual(r.state, "stub");
});

test("slow cable mode: a cable pulled while the answers go out ends the wait with the lost connection", async (t) => {
	const { r } = await radio("stock", { romWindow: 40 });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	let n = 0;
	r.stream.write = async () => { if (++n > 2) throw new DOMException("The device has been lost.", "NetworkError"); };
	const unhandled = [];
	const seen = (e) => unhandled.push(e);
	process.on("unhandledRejection", seen);
	t.after(() => process.off("unhandledRejection", seen));
	await assert.rejects(s.waitForRom(5000, { repeat: 30 }), { name: "NetworkError" });
	await new Promise((ok) => setTimeout(ok, 50));
	assert.equal(unhandled.length, 0);
});

test("slow cable mode: the answer sent ahead every 30 ms gets the load through the same slow cable", async (t) => {
	const { r } = await radio("stock", { romWindow: 40, faults: { slowCable: 60 } });
	t.after(() => r.stop());
	simulateTime(t);
	const s = new Stub(r.stream, { log: quiet });
	const writes = [];
	const write = r.stream.write.bind(r.stream);
	r.stream.write = (d) => { writes.push(Date.now()); return write(d); };
	setTimeout(() => r.powerOn(), 300);	// the answers sent before power-on reach a radio that is off: lost, as on the radio
	const got = await simulated(t, () => s.waitForRom(5000, { repeat: 30 }));
	assert.deepEqual(got, { answered: true });
	const gaps = writes.slice(1).map((x, i) => x - writes[i]);
	assert.ok(gaps.every((g) => g >= 29 && g <= 31), `sent every 30 ms (${gaps.map(Math.round)})`);
	const n = writes.length;
	await simulated(t, () => s.loadThroughRom(stubs.image, stubs.load, () => {}, { answered: true }));
	assert.equal(r.state, "stub");
	assert.ok(writes.length > n, "the blocks followed; the repeating stopped when the greeting came");
	assert.ok(s.repeated);
});

test("slow cable mode on a fast cable: the answers go on after the greeting, so one reaches the ROM in its window", async (t) => {
	const { r } = await radio("stock", { romWindow: 40 });
	t.after(() => r.stop());
	simulateTime(t);
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 100);	// what is sent before then reaches a radio that is off
	assert.deepEqual(await simulated(t, () => s.waitForRom(5000, { repeat: 30 })), { answered: true });
	await simulated(t, () => s.loadThroughRom(stubs.image, stubs.load, () => {}, { answered: true }));
	assert.equal(r.state, "stub");
});

test("slow cable mode: a ROM that took an earlier answer is found by its NAK of a later one", async (t) => {
	const { r } = await radio("stock");
	t.after(() => r.stop());
	r.powerOn();
	await r.stream.write(new Uint8Array([0x02, 0x14, 0x00, 0x03]));	// taken: the ROM waits for blocks
	await new Promise((ok) => setTimeout(ok, 50));
	r.stream.clear();
	const s = new Stub(r.stream, { log: quiet });
	assert.deepEqual(await s.waitForRom(2000, { repeat: 30 }), { answered: true });
	await s.loadThroughRom(stubs.image, stubs.load, () => {}, { answered: true });
	assert.equal(r.state, "stub");
});

test("boot ROM wait: the ROM giving up with no greeting seen ends the wait at once, saying the radio started", async (t) => {
	simulateTime(t);
	const stream = { buf: new Uint8Array(0), clear() { this.buf = new Uint8Array(0); }, take(n) { const b = this.buf.slice(0, n); this.buf = this.buf.slice(n); return b; } };
	const s = new Stub(stream, { log: quiet });
	setTimeout(() => { stream.buf = new Uint8Array([0x00, 0x7F, 0x00, 0x10, 0x00, 0x03]); }, 20);
	const t0 = Date.now();
	await assert.rejects(simulated(t, () => s.waitForRom(5000)), (e) => e.code === "rom-booted" && /started its firmware/.test(e.message));
	assert.ok(Date.now() - t0 < 1000);
});

// Field: a radio whose flash names the application signed off with 00 c0 00 03, which the page didn't know, so it
// went on to load the stub into a radio that had started its firmware
test("boot ROM sign-off: any 256-byte-aligned program flash address, never one of the ROM's own frames", () => {
	for (const b of [[0, 0x10, 0, 3], [0, 0xC0, 0, 3], [0, 0x80, 0x0E, 3], [0, 0, 0x10, 3]]) assert.equal(romSignOffs(Uint8Array.from(b)), 1, b.join(" "));
	for (const b of [[2, 0x24, 0, 3], [2, 5, 0, 3], [2, 0x0A, 0, 3], [2, 0x14, 0, 3], [0, 0, 0, 3], [0, 0x10, 0, 2], [4, 0x10, 0, 3]])
		assert.equal(romSignOffs(Uint8Array.from(b)), 0, b.join(" "));
	// greeting, NAKs and acknowledgements in a row hold none
	assert.equal(romSignOffs(Uint8Array.from([0, 2, 0x24, 0, 3, 2, 0x0A, 0, 3, 2, 5, 0, 3, 2, 0x0A, 0, 3])), 0);
});

const bareStream = () => ({ buf: new Uint8Array(0), sent: 0, clear() { this.buf = new Uint8Array(0); },
	take(n) { const b = this.buf.slice(0, n); this.buf = this.buf.slice(n); return b; }, async write() { this.sent++; },
	say(...b) { this.buf = Uint8Array.of(...this.buf, ...b); } });

test("boot ROM wait: the greeting, answers already on their way and a sign-off: the radio hears nothing (rom-deaf)", async (t) => {
	simulateTime(t);
	const stream = bareStream();
	const lines = [];
	const s = new Stub(stream, { log: (l) => lines.push(l) });
	setTimeout(() => stream.say(0x00, 0x02, 0x24, 0x00, 0x03), 60);
	setTimeout(() => stream.say(0x00, 0xC0, 0x00, 0x03), 140);
	await assert.rejects(simulated(t, () => s.waitForRom(5000, { repeat: 30 })), (e) => e.code === "rom-deaf" && /does not receive what the cable sends/.test(e.message));
	assert.ok(stream.sent >= 2, "answers went out ahead");
	assert.ok(lines.some((l) => /00 c0 00 03/.test(l)), "the log has what came after the greeting");
});

// Field: a PL2303 adapter in a bad state read the line at about 307200 baud whatever the page set, so the greeting came
// in as 70 80 70 00 7c and the sign-off as 00 00 00 7c, and the page listened on for its full 3 minutes
test("boot ROM wait: the greeting and sign-off read at the wrong rate end the wait as a cable that reads badly (rom-garbled)", async (t) => {
	simulateTime(t);
	const stream = bareStream();
	const lines = [];
	const s = new Stub(stream, { log: (l) => lines.push(l) });
	setTimeout(() => stream.say(0x70, 0x80, 0x70, 0x00, 0x7C), 60);
	setTimeout(() => stream.say(0x00, 0x00, 0x00, 0x7C), 115);
	const t0 = Date.now();
	await assert.rejects(simulated(t, () => s.waitForRom(5000, { repeat: 30 })), (e) => e.code === "rom-garbled" && /wrong rate/.test(e.message));
	assert.ok(Date.now() - t0 < 1500, "told within a second of the radio starting");
	assert.ok(lines.some((l) => /70 80 70 00 7c 00 00 00 7c/.test(l)), "the log has the bytes");
});

test("boot ROM wait: a burst of noise, or stray single bytes, then the greeting later: still the greeting", async (t) => {
	simulateTime(t);
	const stream = bareStream();
	const s = new Stub(stream, { log: quiet });
	setTimeout(() => stream.say(0x40), 20);	// the power switch
	setTimeout(() => stream.say(0xFF), 80);
	setTimeout(() => stream.say(0x13, 0x37, 0x00), 450);	// one burst alone
	setTimeout(() => stream.say(0x02, 0x24, 0x00, 0x03), 1000);
	assert.deepEqual(await simulated(t, () => s.waitForRom(3000)), { answered: false });
});

test("boot ROM wait: stray bytes at power-on that look like a sign-off don't end the wait while more follows", async (t) => {
	simulateTime(t);
	const stream = bareStream();
	const s = new Stub(stream, { log: quiet });
	setTimeout(() => stream.say(0x00, 0x40, 0x00, 0x03), 20);
	setTimeout(() => stream.say(0xFF, 0x00), 35);
	setTimeout(() => stream.say(0x02, 0x24, 0x00, 0x03), 120);
	assert.deepEqual(await simulated(t, () => s.waitForRom(3000)), { answered: false });
});

test("simulated boot ROM: a board it starts directly signs off with the address its flash names; a deaf cable is told", async (t) => {
	const direct = Object.keys(C.boards).find((b) => (C.boards[b].rom_entry ?? null) !== null);
	if (!direct) return t.skip("no board the boot ROM starts directly");
	const sim = await c7000Simulation(C, direct);
	const entry = C.boards[direct].rom_entry;
	const progmem = sim.progmem.slice();
	progmem.set([entry & 0xFF, (entry >> 8) & 0xFF, (entry >> 16) & 0xFF, entry >>> 24], 4);	// RadioFoundry's flag
	const r = new FakeC7000({ progmem, dataSize: 0x200000, speed: 200, romWindow: 60, bootTime: 200, romEntry: entry, faults: { deafCable: true } });
	t.after(() => r.stop());
	simulateTime(t);
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await assert.rejects(simulated(t, () => s.waitForRom(5000, { repeat: 30 })), (e) => e.code === "rom-deaf");
	assert.equal(r.state === "booting" || r.state === "firmware", true, "the radio started its firmware");
});

test("simulated boot ROM: unanswered, it says it stops waiting; a second answer is NAKed", async (t) => {
	const { r } = await radio("stock");
	t.after(() => r.stop());
	simulateTime(t);
	r.powerOn();
	await simulated(t, () => sleep(450));
	assert.deepEqual([...r.stream.buf], [0x02, 0x24, 0x00, 0x03, 0x00, 0x10, 0x00, 0x03]);
	r.powerOff();
	r.stream.clear();
	r.powerOn();
	await simulated(t, () => sleep(20));
	await r.stream.write(new Uint8Array([0x02, 0x14, 0x00, 0x03, 0x02, 0x14, 0x00, 0x03]));
	await simulated(t, () => sleep(450));
	assert.deepEqual([...r.stream.buf], [0x02, 0x24, 0x00, 0x03, 0x02, 0x0A, 0x00, 0x03]);
	assert.equal(r.state, "romload");
});

test("blank count: the windows are visited spread over the whole range, each once", async () => {
	const seen = [];
	const fake = { sums: async (mem, a, n) => (seen.push(a), Array.from({ length: n }, () => ({ crc: 0, blank: true }))) };
	const MB = 0x100000;
	const all = await c7.blankCount(fake, "nand", 0, 256 * MB);
	assert.equal(all.sectors, 65536);
	assert.equal(new Set(seen).size, seen.length, "no window twice");
	seen.length = 0;
	let n = 0;
	await c7.blankCount(fake, "nand", 0, 256 * MB, { stop: () => ++n > 8 });
	assert.equal(seen.length, 8);
	assert.ok(Math.max(...seen) > 128 * MB && seen.some((a) => a > 0 && a < 128 * MB), "a short count samples the whole chip");
});

test("a NAND radio: the stub reads the NAND through its NAND path once configured for it, and never writes it", async (t) => {
	const sim = await c7000Simulation(C, "db25d");
	const lay = C.boards.db25d;
	assert.equal(lay.data_flash, false);
	assert.ok(lay.calibration, "the board profile says where the calibration copies are");
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 400, bootTime: 200, nand: { calibration: lay.calibration } });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	s.size.progmem = lay.progmem_size;
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	await s.configure(lay.stub_board, C.led);
	assert.equal(await s.checkId("nand"), "98e2");
	const a = lay.calibration.nand;
	const page = await s.dump("nand", a, a + 0x1000);
	assert.ok(equal(page, r.nand.subarray(a, a + 0x1000)));
	assert.equal(new TextDecoder().decode(page.subarray(0, 4)), lay.calibration.magic);
	assert.ok(equal(await s.dump("nand", 0x40000, 0x50000), r.nand.subarray(0x40000, 0x50000)), "used and blank sectors read back");
	const dm = await c7.blankCount(s, "nand", 0, 0x10000000, { deadline: 300 });
	assert.ok(dm.sectors > 0 && dm.blank <= dm.sectors);
	await assert.rejects(s.writeCmd("nand", new Uint8Array([0x20, 0, 0, 0]), "erase", 100), /only read/);
});

// Field (Sentry OPENDIGITALRADIO-X, a NAND radio's install check, four tries on two days): the stub answered status 0x0D
// for the sector at 0x1740000 every time, and the whole read failed after seven
test("a NAND page whose ECC fails: kept as the chip holds it, the read goes on, the checksum pass leaves it out", async (t) => {
	const sim = await c7000Simulation(C, "db25d");
	const lay = C.boards.db25d;
	const bad = 0x40000 + 0x5000 + 0x800;	// the second page of a used sector
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 200, romWindow: 400, bootTime: 200, nand: { calibration: lay.calibration },
		faults: { nandEcc: [bad] } });
	t.after(() => r.stop());
	const lines = [];
	const s = new Stub(r.stream, { log: (l) => lines.push(l) });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	await s.configure(lay.stub_board, C.led);
	const got = await s.dump("nand", 0x40000, 0x50000);
	assert.ok(equal(got, r.nand.subarray(0x40000, 0x50000)), "every sector read back, the failing one by its pages");
	assert.deepEqual(s.ecc, [0x45000]);
	assert.ok(lines.some((l) => /0x45000: the NAND's ECC can't correct this sector/.test(l)));
	assert.ok(!lines.some((l) => /resuming here/.test(l)), "never asked again as a damaged frame");
	const dm = await c7.blankCount(s, "nand", 0x40000, 0x60000);
	assert.equal(dm?.sectors, 16, "the blank count goes on past its window");
});

test("NAND calibration copies: only those with the magic are kept, and a missing one is named", () => {
	const tune = new Uint8Array(0x1000).fill(0x11);
	tune.set(new TextEncoder().encode("TUNE"));
	const blank = new Uint8Array(0x1000).fill(0xFF);
	const both = c7.calibrationCopies([{ where: "nand", data: tune }, { where: "progmem", data: tune }], "TUNE");
	assert.deepEqual([both.found, both.missing, both.keep.length], [true, null, 2]);
	// a NAND erased after the stock firmware left (seen on a radio, 2026-10-27): the program memory copy alone
	const one = c7.calibrationCopies([{ where: "nand", data: blank }, { where: "progmem", data: tune }], "TUNE");
	assert.deepEqual([one.found, one.missing, one.keep.map((p) => p.where)], [true, "nand", ["progmem"]]);
	const none = c7.calibrationCopies([{ where: "nand", data: blank }, { where: "progmem", data: blank }], "TUNE");
	assert.deepEqual([none.found, none.missing, none.keep.length], [false, null, 2]);
});

test("NAND calibration: found past bad blocks the stock firmware skips, else the copy where the profile says", async () => {
	const tune = new Uint8Array(0x1000).fill(0x11);
	tune.set(new TextEncoder().encode("TUNE"));
	const blank = new Uint8Array(0x1000).fill(0xFF);
	const lay = { nand: 0x280000, magic: "TUNE" };
	const reads = [];
	// one bad block at or below block 20 (seen on a radio, 2026-10-27): the copy is a block later
	const at = (where) => async (a) => (reads.push(a), a === where ? tune : blank);
	const moved = await c7.findNandCalibration(at(0x2A0000), lay);
	assert.equal(moved.addr, 0x2A0000);
	assert.deepEqual(reads, [0x280000, 0x2A0000], "stops at the first copy");
	assert.equal((await c7.findNandCalibration(at(0x280000), lay)).addr, 0x280000);
	const none = await c7.findNandCalibration(at(-1), lay);
	assert.deepEqual([none.addr, none.data[0]], [0x280000, 0xFF]);
});

test("boot ROM ack read: an exact echo is dropped, a partial one waits, anything else fails with its bytes", async (t) => {
	simulateTime(t);
	const stream = { buf: new Uint8Array(0), take(n) { const b = this.buf.slice(0, n); this.buf = this.buf.slice(n); return b; } };
	const s = new Stub(stream, { log: quiet });
	const frame = new Uint8Array([0x02, 0x1B, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00]);
	stream.buf = new Uint8Array([...frame, 0x02, 0x05, 0x00, 0x03]);
	assert.deepEqual(await simulated(t, () => s.romAck(frame, 200)), { ok: true, got: null });
	assert.ok(s.echo);
	stream.buf = new Uint8Array([0x02, 0x05, 0x00, 0x03]);
	assert.equal((await simulated(t, () => s.romAck(frame, 200))).ok, true, "no echo: the ack alone");
	stream.buf = frame.slice(0, 5);
	setTimeout(() => { stream.buf = new Uint8Array([...stream.buf, ...frame.slice(5), 0x02, 0x05, 0x00, 0x03]); }, 20);
	assert.equal((await simulated(t, () => s.romAck(frame, 500))).ok, true, "an echo arriving in pieces");
	s.echo = false;
	stream.buf = new Uint8Array([0x02, 0x1B, 0x01, 0x03, 0x00, 0x01, 0x00, 0x07]);
	const bad = await simulated(t, () => s.romAck(frame, 100));
	assert.equal(bad.ok, false, "a near-echo is not an echo");
	assert.equal(s.echo, false);
	assert.deepEqual([...bad.got.slice(0, 4)], [0x02, 0x1B, 0x01, 0x03]);
	// bytes ahead of the ack (a damaged echo on a CH340 cable): the ack after them counts
	stream.buf = new Uint8Array([0x47, 0x02, 0x00, 0x40, 0x00, 0x00]);
	setTimeout(() => { stream.buf = new Uint8Array([...stream.buf, 0x02, 0x05, 0x00, 0x03]); }, 30);
	assert.equal((await simulated(t, () => s.romAck(frame, 500))).ok, true, "garbage, then the ack");
	assert.equal(stream.buf.length, 0);
	// a NAK ends the wait at once
	stream.buf = new Uint8Array([0x00, 0x00, 0x02, 0x0A, 0x00, 0x03]);
	const t0 = Date.now();
	const nak = await simulated(t, () => s.romAck(frame, 5000));
	assert.ok(!nak.ok && Date.now() - t0 < 500);
	stream.buf = new Uint8Array(0);
	const t1 = Date.now();
	assert.deepEqual(await simulated(t, () => s.romAck(frame, 30)), { ok: false, got: new Uint8Array(0) }, "silence");
	assert.ok(Date.now() - t1 >= 30 && Date.now() - t1 < 40, "silence ends the wait on time");
});

test("boot ROM path: load, read with damaged frames, write, reset into RadioFoundry", async (t) => {
	const { sim, r } = await radio("stock", { faults: { flip: 0.05 } });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	assert.equal(r.state, "stub");
	await s.configure(C.boards.dm1801pro.stub_board, C.led);
	assert.equal(r.stubCfg.board, 2, "the DM-1801 Pro profile reached the stub");
	await s.setupLed(C.led.red, C.led.green);
	const progmem = await s.dump("progmem", 0, C.progmem_size);
	assert.ok(equal(progmem, sim.progmem), "program memory read exactly despite damaged frames");
	assert.ok(s.retried > 0, "damaged frames were asked for again");
	const what = await c7.analyze(progmem, sim.c, "dm1801pro");
	assert.equal(what.firmware, "stock");
	assert.equal(what.codec.codeAddr, sim.codec.codeAt);
	const d = await c7.decide(sim.c, "dm1801pro", { flashCodec: what.codec });
	assert.equal(d.mode, "write");
	const image = sim.progmem.slice(0x40000, 0x70000);
	image.set(new TextEncoder().encode("RadioFoundry"), 0x2000);
	const [start, data] = c7.target(sim.c, "dm1801pro", image, d.slot);
	const states = new Map();
	r.faults.flip = 0;
	const res = await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end, onSector: (a, st) => states.set(a, st) });
	assert.ok(res.written > 0);
	assert.ok(equal(r.progmem.subarray(0, 0xC000), sim.progmem.subarray(0, 0xC000)), "bootloader untouched");
	assert.ok(equal(r.progmem.subarray(0xC000), data), "application and slot written");
	assert.equal(states.get(0xC000), "written");
	await s.ledSequence(DONE_LED);
	await s.resetChip();
	const ev = r.events.filter((e) => e === "soft-mark" || e === "wdt-off" || e === "reset");
	assert.deepEqual(ev.slice(-3), ["soft-mark", "wdt-off", "reset"], "the restart-cause mark, then the watchdog off, then the soft reset");
	await new Promise((ok) => setTimeout(ok, 1500));
	assert.equal(r.state, "firmware");
	const p = await probe(new Link(r.stream));
	assert.equal(p.board, "DM-1801 Pro");
	assert.equal(p.codec, "dm1801pro-049");
});

// A radio's LED pins may be other pins on another radio (a TX supply, a knob input): the stub must drive only the
// board's own, from its first instruction (the parameter block) and after CONFIG and the LED setup
test("every C7 board: the stub drives only the board's LED pins, from the boot ROM load on", async (t) => {
	for (const [id, b] of Object.entries(C.boards)) {
		const led = ledFor(C, id);
		assert.deepEqual(led, b.stub_board.led, `${id}: its own pins`);
		const r = new FakeC7000({ progmem: new Uint8Array(0x100000).fill(0xFF), dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200 });
		t.after(() => r.stop());
		const s = new Stub(r.stream, { log: quiet });
		setTimeout(() => r.powerOn(), 50);
		await s.waitForRom(5000);
		const image = stubFor(C, id, stubs.image);
		assert.equal(image.length, stubs.image.length);
		// a SoC of a radio with two also gets its UART, latch and key (checked above)
		assert.ok(b.stub_board.pair || (equal(image.subarray(0, 0xA8), stubs.image.subarray(0, 0xA8)) && equal(image.subarray(0xB0), stubs.image.subarray(0xB0))),
			`${id}: only the LED pins change`);
		await s.loadThroughRom(image, stubs.load);
		const pins = [...new Set([led.red, led.green])].sort();	// none: both 255
		assert.deepEqual([...r.ledPins].sort(), pins, `${id}: the stub starts on the board's LED pins`);
		await s.configure(b.stub_board);
		assert.deepEqual([...r.configs.at(-1).subarray(10, 12)], [led.red, led.green], `${id}: CONFIG carries the board's LED pins`);
		await s.setupLed(led.red, led.green);
		assert.deepEqual([...r.ledPins].sort(), pins, `${id}: no other pin driven`);
		r.stop();
	}
	assert.ok(Object.values(C.boards).some((b) => b.stub_board.led.red !== C.led.red), "a board whose LEDs are not the stub's own");
	// every board on the stub's own pins gets the image byte for byte as before per-board pins, so an install on
	// one of them loads the very stub it always did
	const own = Object.keys(C.boards).filter((id) => ledFor(C, id).red === C.led.red && ledFor(C, id).green === C.led.green);
	assert.ok(own.includes("dm1801pro"), `boards on the stub's own pins: ${own.join(", ")}`);
	for (const id of own) assert.ok(equal(stubFor(C, id, stubs.image), stubs.image), `${id}: on the stub's own pins, gets the image as it is`);
});

test("simulated radio: after the stub's reset the host link stays silent until a power cycle, as on the real radios", async (t) => {
	const { r } = await radio("rfoundry", { faults: { silentAfterReset: true } });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	await s.resetChip();
	const ev = r.events.filter((e) => e === "soft-mark" || e === "wdt-off" || e === "reset");
	assert.deepEqual(ev.slice(-3), ["soft-mark", "wdt-off", "reset"], "the restart-cause mark, then the watchdog off, then the soft reset");
	await new Promise((ok) => setTimeout(ok, 1500));
	assert.equal(r.state, "firmware");
	assert.equal(await probe(new Link(r.stream, { timeout: 500 })), null, "no answer after the soft reset");
	r.powerOff();
	r.powerOn();
	await new Promise((ok) => setTimeout(ok, 1500));
	assert.equal((await probe(new Link(r.stream))).board, "DM-1801 Pro", "answers after the power cycle");
});

test("RadioFoundry path: no buttons, keep the codec, write only what changed", async (t) => {
	const { sim, r } = await radio("rfoundry");
	t.after(() => r.stop());
	r.powerOn();
	await new Promise((ok) => setTimeout(ok, 800));
	assert.equal(r.state, "firmware");
	const link = new Link(r.stream);
	assert.equal((await probe(link)).codec, "dm1801pro-049");
	assert.ok(await Stub.rfoundryOffer(link));
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	assert.equal(r.state, "stub");
	assert.ok(s.v6 && s.v6.run === 0x30000, "HELLO v6 reports the run address");
	const image0 = r.progmem.slice(0xC000, 0xC000 + 0x40000);
	const [st0, d0] = c7.target(sim.c, "dm1801pro", image0, null);
	await assert.rejects(s.writeProgram(d0, st0, { appStart: C.app_start, appEnd: C.app_end }), /configuration/, "no write before CONFIG");
	await s.configure(C.boards.dm1801pro.stub_board, C.led);
	const slot = await s.dump("progmem", C.boards.dm1801pro.slot[0], C.boards.dm1801pro.slot[1]);
	assert.ok(await c7.parseSlot(sim.c, "dm1801pro", slot), "the slot in flash checks");
	const image = r.progmem.slice(0xC000, 0xC000 + 0x40000);
	image[0x21000] ^= 0xFF;
	const before = r.progmem.slice(0xE8000);
	const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
	const order = [];
	const res = await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end, onSector: (a, st) => st === "written" && order.push(a) });
	// the changed sector and the application's start sector, which went blank first and is written last
	assert.deepEqual(res, { written: 2, same: 62 });
	assert.deepEqual(order, [0x2D000, C.app_start]);
	assert.ok(equal(r.progmem.subarray(0xE8000), before), "codec slot kept");
});

test("the link check before the first erase, and an install carried on through the loader after a drop", async (t) => {
	for (const stubWrite of [true, false]) {
		const { sim, r } = await radio("rfoundry", { stubWrite, faults: { probeDamage: 1 } });
		t.after(() => r.stop());
		r.powerOn();
		await new Promise((ok) => setTimeout(ok, 800));
		const s = new Stub(r.stream, { log: quiet });
		await s.enterFromRFoundry(stubs.image);
		await s.configure(C.boards.dm1801pro.stub_board, C.led);
		const image = r.progmem.slice(0xC000, 0xC000 + 0x40000);
		for (const off of [0x1000, 0x5000, 0x9000, 0x0]) image[off + 7] ^= 0xFF;
		const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
		const opts = { appStart: C.app_start, appEnd: C.app_end };
		const before = r.progmem.slice();
		// a damaged frame in the check: nothing erased or written, the cable named
		await assert.rejects(keepWriting(s, () => s.writeProgram(data, start, opts)),
			(e) => e instanceof CableError && e.code === "unreliable", `v${stubWrite ? 7 : 6}: the check stops the install`);
		assert.ok(equal(r.progmem, before) && !s.touched, "nothing erased or written");
		// a drop after the first write: the same install carries on and writes only what still differs
		const write = r.stream.write.bind(r.stream);
		let n = 0;
		r.stream.write = async (b) => {
			if (s.touched && ++n === 3) throw new DOMException("the device has been lost", "NetworkError");
			return write(b);
		};
		const logs = [];
		await keepWriting(s, () => s.writeProgram(data, start, opts), { log: (m) => logs.push(m) });
		assert.ok(equal(r.progmem.subarray(start, start + data.length), data), "image written");
		assert.ok(logs.some((m) => /carries on/.test(m)), logs.join("\n"));
		// a link that stays down: no firmware, the loader still runs; Try Again (the same write) finishes
		image[0x2007] ^= 0xFF;
		const [, data2] = c7.target(sim.c, "dm1801pro", image, null);
		r.stream.write = async (b) => { if (b.length > 200) throw new DOMException("the device has been lost", "NetworkError"); return write(b); };
		await assert.rejects(keepWriting(s, () => s.writeProgram(data2, start, opts)), (e) => e instanceof UncommittedError);
		assert.equal(r.state, "stub", "the loader still runs");
		r.stream.write = write;
		assert.equal(await s.committed(C.app_start), false, "the start sector reads blank until the install ends");
		// a new visit that takes the loader over (nothing in this session erased) sees that from the flash: a damaged
		// link check then is no "nothing was erased" cable notice, and the install carries on
		const s2 = new Stub(r.stream, { log: quiet });
		assert.ok(await s2.attach(), "Try Again finds the loader");
		await s2.configure(C.boards.dm1801pro.stub_board, C.led);
		r.faults.probeDamage = 99;
		const err = await keepWriting(s2, () => s2.writeProgram(data2, start, opts)).catch((e) => e);
		assert.ok(err instanceof UncommittedError && !/nothing was erased/.test(err.message), String(err));
		assert.ok(s2.touched, "touched from the flash");
		r.faults.probeDamage = 0;
		await keepWriting(s2, () => s2.writeProgram(data2, start, opts));
		assert.ok(equal(r.progmem.subarray(start, start + data2.length), data2), "Try Again finished the install");
		assert.equal(await s2.committed(C.app_start), true);
		// the one fact is read again at the start of each run: what an earlier run believed doesn't stay
		s2.touched = true;
		await s2.writeProgram(data2, start, opts);
		assert.equal(s2.mayBeIncomplete(), false, "a committed radio, read again: complete");
		// a link that fails on the read just before the first erase: the radio as it was, not "may be incomplete"
		image[0x3007] ^= 0xFF;
		const [, data3] = c7.target(sim.c, "dm1801pro", image, null);
		const sums = s2.sums.bind(s2), mid = r.progmem.slice();
		let reads = 0;
		s2.sums = async (mem, a, n) => {
			if (a === C.app_start && n === 1 && ++reads === 1) throw new DOMException("the device has been lost", "NetworkError");
			return sums(mem, a, n);
		};
		const pre = await keepWriting(s2, () => s2.writeProgram(data3, start, opts)).catch((e) => e);
		s2.sums = sums;
		assert.ok(!(pre instanceof UncommittedError) && /device has been lost/.test(pre.message), String(pre));
		assert.ok(!s2.mayBeIncomplete() && equal(r.progmem, mid), "nothing erased: the firmware complete, as it was");
	}
});

test("keepWriting: a failed reconnect uses a try, the count is real, and the error is the install's own", async () => {
	for (const [tries, fails, want] of [[3, 1, "done"], [3, 9, 3], [2, 9, 2]]) {
		let runs = 0, reconnects = 0;
		const stub = { touched: true, mayBeIncomplete() { return this.touched; }, reconnect: async () => { if (++reconnects <= fails) throw new StubError("connect the radio again, then switch it off and on"); } };
		const logs = [];
		const res = await keepWriting(stub, async () => { stub.runWrote = true; if (++runs === 1) throw new DOMException("the device has been lost", "NetworkError"); return "done"; },
			{ tries, log: (m) => logs.push(m) }).catch((e) => e);
		if (want === "done") {
			assert.equal(res, "done", "a second reconnect within the budget carries on");
			assert.deepEqual(logs.map((m) => m.match(/try (\d) of/)[1]), ["2", "3"]);
			continue;
		}
		assert.ok(res instanceof UncommittedError, String(res));
		assert.equal(runs, 1);
		assert.match(res.message, new RegExp(`and ${want} tries did not`));
		assert.doesNotMatch(res.message, /switch it off/, "no reconnect advice in the final message");
		assert.match(res.cause.message, /device has been lost/);
	}
});

test("keepWriting: a refusal passes through as itself, and only a link fault after this run's first write is tried again", async () => {
	const stub = { touched: true, mayBeIncomplete() { return this.touched; }, reconnect: async () => { reconnects++; } };
	let reconnects = 0, runs = 0;
	const refused = refusal("refusing to write outside the application area", { codecGuard: true });
	const got = await keepWriting(stub, async () => { runs++; throw refused; }).catch((e) => e);
	assert.ok(got === refused && got.codecGuard, "the refusal itself, its flags kept");
	assert.equal(runs, 1);
	// the link drops before this run erased anything: no retry, the radio may still have no firmware
	runs = 0;
	const early = await keepWriting(stub, async () => { runs++; throw new DOMException("the device has been lost", "NetworkError"); }).catch((e) => e);
	assert.ok(early instanceof UncommittedError && runs === 1 && reconnects === 0, String(early));
	// a check that fails after a write (the radio's own answer, not the link): no retry either
	runs = 0;
	const answer = await keepWriting(stub, async () => { runs++; stub.runWrote = true; throw new StubError("0xc000: the sector reads back wrong after 3 writes"); }).catch((e) => e);
	assert.ok(answer instanceof UncommittedError && runs === 1 && /reads back wrong/.test(answer.message), String(answer));
	assert.ok(isTransport(new DOMException("the device has been lost", "NetworkError")) && isTransport(Object.assign(new StubError("no clean reply"), { transport: true })));
	assert.ok(!isTransport(new StubError("refused")));
	// only a link's own failures count: a bug or a plain error is never taken for a cable drop
	for (const e of [new TypeError("x is not a function"), new ReferenceError("y is not defined"), new RangeError("bad length"), new Error("something else")]) assert.ok(!isTransport(e), e.name);
	assert.ok(isTransport(Object.assign(new Error("stalled"), { name: "CableError" })) && isTransport(new DOMException("gone", "NotFoundError")));
});

test("a link check stopped mid-stream waits for the rest, so the restart's replies aren't lost in it", async () => {
	const s = new Stub({ buf: new Uint8Array(0), clear() {} }, { log: quiet });
	const steps = [];
	s.probeLen = () => 64;
	s.request = async () => { throw Object.assign(new StubError("refused"), { status: BADOP }); };
	s.linkBlocks = async () => { throw new FrameError("frame checksum"); };
	s.drain = async () => { steps.push("drain"); return true; };
	await assert.rejects(s.checkLink(), (e) => e instanceof CableError && e.code === "unreliable");
	assert.deepEqual(steps, ["drain"]);
});

test("the link check on the radio's own USB port: one damaged read is repeated, a second one stops it without blaming a cable", async () => {
	for (const [bad, code] of [[1, null], [2, "unreliable_usb"]]) {
		const port = { getInfo: () => ({ usbVendorId: 0x1FC9, usbProductId: 0x0094 }) };
		const s = new Stub({ buf: new Uint8Array(0), clear() {}, port }, { log: quiet });
		let reads = 0;
		s.probeLen = () => 64;
		s.request = async () => { throw Object.assign(new StubError("refused"), { status: BADOP }); };
		s.linkBlocks = async () => {
			if (++reads <= bad) throw new FrameError("frame short (3863 of 4103 bytes)");
			return 64 * 1024;
		};
		s.drain = async () => true;
		if (code) await assert.rejects(s.checkLink(), (e) => e instanceof CableError && e.code === code && /nothing was erased/.test(e.message));
		else await s.checkLink();
	}
});

test("the link check reads the bootloader area below the application, full sectors on a rerun too", async (t) => {
	const { r } = await radio("rfoundry", { stubWrite: true });
	t.after(() => r.stop());
	r.powerOn();
	await new Promise((ok) => setTimeout(ok, 800));
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	await s.configure(C.boards.dm1801pro.stub_board, C.led);
	r.progmem.fill(0xFF, C.app_start, C.app_start + 0x10000);	// a stopped install: the application's start reads blank
	r.progmem.set(Uint8Array.from({ length: 0x8000 }, (_, i) => (i * 7 + 3) & 0xFF), 0x1000);
	const moved = await s.linkBlocks(8);
	assert.ok(moved >= 8 * 4096, `${moved} bytes for 8 sectors`);
	// the restart out of the loader reads the start sector first: blank, so it is refused and nothing is sent
	await assert.rejects(s.restartFirmware(C.app_start), (e) => e.refusal && /no complete firmware/.test(e.message));
	assert.equal(r.state, "stub");
});

test("protocol 7 writes a sector in one request and checks its read-back CRC; protocol 6 keeps the SPI path", async (t) => {
	for (const stubWrite of [true, false]) {
		const { sim, r } = await radio("rfoundry", { stubWrite, faults: { badWrite: stubWrite ? 1 : 0 } });
		t.after(() => r.stop());
		r.powerOn();
		await new Promise((ok) => setTimeout(ok, 800));
		const s = new Stub(r.stream, { log: quiet });
		await s.enterFromRFoundry(stubs.image);
		await s.configure(C.boards.dm1801pro.stub_board, C.led);
		assert.equal(s.sectorOp, stubWrite, `HELLO v${stubWrite ? 7 : 6}`);
		const image = r.progmem.slice(0xC000, 0xC000 + 0x40000);
		for (const off of [0x1000, 0x5000, 0x9000]) image[off + 7] ^= 0xFF;
		image.fill(0xFF, 0x20000, 0x21000);		// a sector left erased
		const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
		const writes = r.writes, retried = s.retried;
		const res = await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end });
		assert.equal(res.written, 5, "the four changed sectors and the application's start sector");
		assert.ok(equal(r.progmem.subarray(start, start + data.length), data), "image written");
		if (stubWrite) {
			assert.equal(r.writes - writes, 8, "the start sector's erase, one WRITE per sector, one again for the sector that read back wrong, and the start sector's first page");
			assert.equal(s.retried, retried, "a wrong read-back is a write again, not a damaged frame");
		} else assert.ok(r.writes - writes > 4 * 4, "erase and page programs as separate SPI requests");
	}
});

test("the start sector goes in last, its first page last of all: a stop before that page reads not committed", async (t) => {
	for (const stubWrite of [true, false]) {
		const { sim, r } = await radio("rfoundry", { stubWrite });
		t.after(() => r.stop());
		r.powerOn();
		await new Promise((ok) => setTimeout(ok, 800));
		const s = new Stub(r.stream, { log: quiet });
		await s.enterFromRFoundry(stubs.image);
		await s.configure(C.boards.dm1801pro.stub_board, C.led);
		const image = r.progmem.slice(0xC000, 0xC000 + 0x10000);
		for (const off of [0x7, 0x1007, 0x3007]) image[off] ^= 0xFF;
		const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
		const order = [], writeSector = s.writeSector.bind(s), writeCmd = s.writeCmd.bind(s);
		s.writeSector = (a, d) => { order.push(`sector 0x${a.toString(16)}`); return writeSector(a, d); };
		s.writeCmd = (mem, tx, what, ms) => {
			const a = (tx[1] << 16) | (tx[2] << 8) | tx[3];
			if (tx[0] === 0x02 && a === C.app_start) {
				order.push("first page");
				if (s.cut) throw new DOMException("the device has been lost", "NetworkError");
			}
			return writeCmd(mem, tx, what, ms);
		};
		const opts = { appStart: C.app_start, appEnd: C.app_end };
		s.cut = true;
		await assert.rejects(s.writeProgram(data, start, opts), /device has been lost/);
		const at = C.app_start - start;
		assert.ok(equal(r.progmem.subarray(C.app_start + 256, C.app_start + 4096), data.subarray(at + 256, at + 4096)), "the start sector's body is in");
		assert.ok(r.progmem.subarray(C.app_start, C.app_start + 256).every((b) => b === 0xFF), "its first page is not");
		assert.equal(await s.committed(C.app_start), false, `v${stubWrite ? 7 : 6}: a stop before the first page reads not committed`);
		s.cut = false;
		order.length = 0;
		await s.writeProgram(data, start, opts);
		assert.equal(order.at(-1), "first page", order.join(", "));
		assert.equal(order.at(-2), `sector 0x${C.app_start.toString(16)}`, order.join(", "));
		assert.equal(await s.committed(C.app_start), true);
	}
});

test("a start sector body that reads back wrong never gets its first page: no commit over a bad body", async (t) => {
	for (const stubWrite of [true, false]) {
		const { sim, r } = await radio("rfoundry", { stubWrite });
		t.after(() => r.stop());
		r.powerOn();
		await new Promise((ok) => setTimeout(ok, 800));
		const s = new Stub(r.stream, { log: quiet });
		await s.enterFromRFoundry(stubs.image);
		await s.configure(C.boards.dm1801pro.stub_board, C.led);
		const image = r.progmem.slice(0xC000, 0xC000 + 0x10000);
		for (const off of [0x7, 0x1007]) image[off] ^= 0xFF;
		const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
		const writeSector = s.writeSector.bind(s);
		s.writeSector = async (a, d) => {
			const crc = await writeSector(a, d);
			if (a !== C.app_start || d.every((b) => b === 0xFF)) return crc;
			r.progmem[a + 300] ^= 0x08;
			return crc === null ? null : crc32(r.progmem.subarray(a, a + 4096));
		};
		await assert.rejects(s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end }), /after 3 writes/);
		assert.ok(r.progmem.subarray(C.app_start, C.app_start + 256).every((b) => b === 0xFF), "the first page stays blank");
		assert.equal(await s.committed(C.app_start), false, `v${stubWrite ? 7 : 6}: not committed`);
	}
});

test("protocol 7: a write-protected or stuck flash stops the write with a plain reason, nothing written", async (t) => {
	for (const [status, why] of [[0x0F, /write-protected/], [0x0C, /stayed busy/]]) {
		const { sim, r } = await radio("rfoundry", { faults: { writeStatus: status } });
		t.after(() => r.stop());
		r.powerOn();
		await new Promise((ok) => setTimeout(ok, 800));
		const s = new Stub(r.stream, { log: quiet });
		await s.enterFromRFoundry(stubs.image);
		await s.configure(C.boards.dm1801pro.stub_board, C.led);
		const image = r.progmem.slice(0xC000, 0xC000 + 0x40000);
		image[0x1007] ^= 0xFF;
		const before = r.progmem.slice();
		const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
		await assert.rejects(s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end }), (e) => e instanceof StubError && why.test(e.message));
		assert.ok(equal(r.progmem, before), "the flash is as it was");
	}
});

test("RadioFoundry without stub entry says so; the stub refuses writes outside the application", async (t) => {
	const { r } = await radio("rfoundry-nostub");
	t.after(() => r.stop());
	r.powerOn();
	await new Promise((ok) => setTimeout(ok, 800));
	assert.equal(await Stub.rfoundryOffer(new Link(r.stream)), null);
	const s = new Stub(r.stream, { log: quiet });
	await assert.rejects(s.enterFromRFoundry(stubs.image), StubError);
	await assert.rejects(s.writeProgram(new Uint8Array(4096), 0x8000, { appStart: C.app_start, appEnd: C.app_end }), /outside the application/);
});

test("no radio: waiting for the boot ROM ends with a clear error", async (t) => {
	const { r } = await radio();
	t.after(() => r.stop());
	await assert.rejects(new Stub(r.stream).waitForRom(300), /boot ROM did not answer/);
});

test("a codec from a stock file or a program memory backup", async () => {
	const { sim } = await radio();
	const got = await c7.codecFromFile(sim.progmem, sim.c, "dm1801pro");
	assert.equal(got.codeAddr, sim.codec.codeAt);
	await assert.rejects(c7.codecFromFile(new Uint8Array(1000), sim.c, "dm1801pro"), c7.CodecError);
	// what each failure is, for the page's explanation (explain.js): not a vendor file, another radio's backup, no map
	await assert.rejects(c7.codecFromFile(new Uint8Array(1000), sim.c, "dm1801pro"), (e) => e.code === "not-vendor");
	await assert.rejects(c7.codecFromFile(new Uint8Array(sim.progmem.length), sim.c, "dm1801pro"), (e) => e.code === "not-vendor");
	assert.throws(() => c7.slotBytes({ ...sim.c, codec_maps: [] }, "dm1801pro", got), (e) => e.code === "unmapped");
	// the same build in the radio, its codec without a map: the check step's analysis completes (the backup is saved) and
	// names it a codec the page doesn't know, so the codec step asks for a stock file instead of failing the read
	const unmapped = await c7.analyze(sim.progmem, { ...sim.c, codec_maps: [] }, "dm1801pro");
	assert.equal(unmapped.firmware, "stock");
	assert.equal(unmapped.codec, null);
	assert.equal(unmapped.otherCodec, true);
	assert.equal(await c7.decide(sim.c, "dm1801pro", { flashCodec: unmapped.codec }), null);
	const slot = c7.slotBytes(sim.c, "dm1801pro", got);
	assert.equal((await c7.decide(sim.c, "dm1801pro", { savedSlot: slot })).source, "browser");
	// a codec slot that came with the user's firmware file has no name of its own: its text must not print an empty one
	const fromImage = await c7.decide(sim.c, "dm1801pro", { fileCodec: slot });
	assert.equal(fromImage.source, "image");
	const text = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url)));
	for (const src of ["radio", "browser", "file", "image", "first", "moved"]) assert.ok(text[`flash.c7.codec.from_${src}`], src);
	assert.ok(!text["flash.c7.codec.from_image"].includes("{name}"));
	assert.equal(await c7.decide(sim.c, "dm1801pro", {}), null);
	assert.equal((await c7.decide(sim.c, "dm1801pro", { allowNone: true })).mode, "none");
	assert.equal(crc32(slot.subarray(128, 136)), crc32(c7.sigBytes(sim.c)));
});

test("the original firmware goes back from its vendor file, without a backup", async (t) => {
	const { sim, r } = await radio("rfoundry");
	t.after(() => r.stop());
	// a vendor file as the manufacturer ships it: the 256-byte BFUV32-V2 header, then the application
	let end = C.app_end;
	while (end > C.app_start && sim.progmem[end - 1] === 0xFF) end--;
	const file = new Uint8Array(256 + end - C.app_start).fill(0);
	file.set(new TextEncoder().encode("BFUV32-V2"), 0);
	file.set(new TextEncoder().encode("END"), 0xFD);
	file.set(sim.progmem.subarray(C.app_start, end), 256);
	const fb = { ...json("flash-boards.json"), c7000: sim.c };
	const opened = await openVendorFile("DM1801Pro.bin", file, fb, "dm1801pro");
	assert.equal(opened.best?.match.board, "dm1801pro", "identified for this radio");
	const bundle = vendorBundle({ id: "dm1801pro", name: "DM-1801 Pro", flash: { board: "dm1801pro" } }, opened.best, sim.c);
	assert.ok(hasC7Backup(bundle), "the restore task takes it as it takes a backup");
	assert.equal(bundle.meta.vendor_file, "DM1801Pro.bin");
	const [start, data] = c7.restoreTarget(sim.c, bundle.parts.get("c7000-progmem").data);
	assert.equal(start, C.app_start);
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	await s.configure(C.boards.dm1801pro.stub_board, C.led);
	assert.ok(!equal(r.progmem.subarray(C.app_start, C.app_end), sim.progmem.subarray(C.app_start, C.app_end)), "RadioFoundry runs before");
	await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end });
	assert.ok(equal(r.progmem.subarray(0, C.app_end), sim.progmem.subarray(0, C.app_end)), "the original firmware is back, the codec slot erased");
	// a file larger than the application area is refused, as a fault in the page (the file was identified)
	assert.throws(() => c7.progmemFromFile(sim.c, "dm1801pro", new Uint8Array(256 + C.app_end).fill(1)), (e) => e.code === "internal");
	// a build whose codec no profile describes has the signature every C-SKY radio's codec starts with, which tells no
	// radio: it is credited to none (not to the page's radio), explained as unmapped, and never written back
	const changed = file.slice();
	changed[256 + sim.codec.codeAt - C.app_start + 16] ^= 0xFF;
	for (const board of Object.keys(sim.c.boards)) {
		const o = await openVendorFile("DM1801Pro-new.bin", changed, fb, board);
		assert.equal(o.best, null, board);
		assert.equal(o.files[0].match.board, null);
		assert.equal(explain.pickProblem(o, board, { need: "key" }).problem, "unmapped", board);
	}
	const forged = { path: "x.bin", data: changed, match: { board: "dm1801pro", kind: "codec-unmapped" } };
	assert.throws(() => vendorBundle({ id: "dm1801pro", name: "DM-1801 Pro", flash: { board: "dm1801pro" } }, forged, sim.c), (e) => e.code === "unmapped");
	// on an STM32 radio's page it is no vendor file of that radio
	assert.equal(explain.pickProblem(await openVendorFile("DM1801Pro-new.bin", changed, fb, "md380"), "md380").problem, "not-vendor");
});

test("factory calibration: the first page of the stock codeplug area with the profile's ID byte, and only in that area", () => {
	const lay = C.boards.dm1801pro.calibration;
	assert.ok(lay.area && lay.page_id !== undefined, "a data flash radio's profile gives the area and the page ID");
	for (const [id, b] of Object.entries(C.boards)) assert.ok(b.calibration, `${id}: every board says where its calibration is`);
	const area = new Uint8Array(lay.area + 0x2000).fill(0xFF);
	assert.equal(c7.findCalibration(area, lay), -1);
	area[0x0FFF] = lay.page_id;			// page 0 isn't a codeplug page
	area[lay.area + 0xFFF] = lay.page_id;		// past the area
	assert.equal(c7.findCalibration(area, lay), -1);
	area[0x7CFFF] = lay.page_id;
	area[0x9CFFF] = lay.page_id;
	assert.equal(c7.findCalibration(area, lay), 0x7C000);
	// the simulated radio carries one where the DM-1801 Pro examined had it
	assert.equal(c7.findCalibration(new FakeC7000({ progmem: new Uint8Array(0x100000) }).q128, lay), 0x7C000);
});

// Slots (docs/spec/codec-placement.md): the same bytes as hrc7000_codec.py, read back; a version 1 slot from before the
// code moved, and a build without a codec map, are refused
test("a codec with a map gets hrc7000_codec.py's slot; a version 1 slot or a build without a map is refused", async () => {
	const fx = json("c7000.json").v2;
	const want = bin("c7000_slot_v2.bin");
	const c = { ...C, codec_maps: { [fx.map.profile]: fx.map }, boards: { ...C.boards, db25d: { ...C.boards.db25d, run: fx.run } } };
	const r = await c7.parseSlot(c, "db25d", want);
	assert.ok(r && r.version === 2 && r.length === want.length);
	const w = (i) => want[4 * i] | (want[4 * i + 1] << 8) | (want[4 * i + 2] << 16) | (want[4 * i + 3] * 2 ** 24);
	const code = want.slice(w(2), w(2) + w(3)), tables = want.slice(w(5), w(5) + w(6));
	const profile = { name: "synthetic", run: w(4), tables_ram: w(7), entries: Array.from({ length: 7 }, (_, i) => w(8 + i)), tag: w(15) };
	const got = { profile, code, tables, codeSha: await sha256(code) };
	assert.ok(equal(c7.slotBytes(c, "db25d", got), want), "the same bytes as hrc7000_codec.py");
	assert.equal(await c7.parseSlot({ ...c, boards: { ...c.boards, db25d: { ...c.boards.db25d, run: [fx.run[0], fx.run[0] + 0x1000] } } }, "db25d", want), null,
		"a codec bigger than the window is refused");
	const v1 = want.slice();
	v1[4] = 1;
	assert.equal(await c7.parseSlot(c, "db25d", v1), null, "a version 1 slot is refused");
	assert.equal(await c7.decide(c, "db25d", { savedSlot: v1 }), null, "and isn't written from a saved copy");
	assert.throws(() => c7.slotBytes({ ...c, codec_maps: {} }, "db25d", got), /no codec map/);
	const bad = code.slice();
	bad.fill(0, 0x40, 0x44);
	assert.throws(() => c7.slotBytes(c, "db25d", { ...got, code: bad }), /doesn't hold/);
});

test("backup choices: the firmware memory on a first install, never all channels and settings unless asked", () => {
	assert.deepEqual(backupChoices(true, true), { progmem: true, cal: true, q128: false });
	assert.deepEqual(backupChoices(false, true), { progmem: false, cal: true, q128: false });
	assert.deepEqual(backupChoices(true, false), { progmem: true, cal: false, q128: false });
});

test("read times: pessimistic, from the radio's count of blank sectors, else the board's rate, else every sector used", () => {
	const MB = 0x100000;
	// a data memory 98 % blank: 82 used sectors whole (336 KB) and 4096 records, 43 s on the wire, plus the checksum pass
	const data = c7.readSeconds(16 * MB, { sizing: { sectors: 4096, blank: 4014, ms: 6000 } });
	assert.equal(data.upTo, false);
	assert.ok(data.seconds > 45 && data.seconds < 52, `${data.seconds}`);
	// half counted: the share counted stands for the whole range, and the checksum time grows with it
	const half = c7.readSeconds(16 * MB, { sizing: { sectors: 2048, blank: 2007, ms: 3000 } });
	assert.ok(Math.abs(half.seconds - data.seconds) < 1);
	// a full program memory: about 2 min
	const pm = c7.readSeconds(MB, { sizing: { sectors: 256, blank: 0, ms: 1000 } });
	assert.ok(pm.seconds > 110 && pm.seconds < 125, `${pm.seconds}`);
	// how well the used sectors pack isn't counted: least takes them packed to BEST_PACK. A data memory 15 % used read
	// in 2.25 min on the bench, between the two
	const used = c7.readSeconds(16 * MB, { sizing: { sectors: 4096, blank: 3458, ms: 3000 } });
	assert.ok(used.least < 135 && used.seconds > 135, `${used.least} ${used.seconds}`);
	assert.ok(pm.least < pm.seconds / 2, `${pm.least}`);
	// a full data memory: about 10 to 31 min
	const full = c7.readSeconds(16 * MB, { sizing: { sectors: 4096, blank: 0, ms: 3000 } });
	assert.ok(full.least > 9 * 60 && full.seconds > 30 * 60, `${full.least} ${full.seconds}`);
	// a measured rate replaces the bench one, but never beats the line
	assert.ok(c7.readSeconds(MB, { sizing: { sectors: 256, blank: 0, ms: 0 }, rate: 4500 }).seconds > 2 * 115);
	assert.ok(c7.readSeconds(MB, { sizing: { sectors: 256, blank: 0, ms: 0 }, rate: 1e6 }).seconds > MB / 11520);
	assert.deepEqual(c7.readSeconds(2 * MB, { plainRate: 46000 }), { seconds: 2 * MB / 46000, upTo: false });
	// nothing known: every sector used, about 31 min for 16 MB, said as "up to"
	const worst = c7.readSeconds(16 * MB);
	assert.equal(worst.upTo, true);
	assert.ok(worst.seconds > 30 * 60 && worst.seconds < 33 * 60, `${worst.seconds}`);
});

test("the radio counts its blank sectors without sending data; a deadline or a stop ends the count early", async (t) => {
	const { sim, r } = await radio();
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	const want = (mem, from, to) => {
		let n = 0;
		for (let a = from; a < to; a += 0x1000) n += mem.subarray(a, a + 0x1000).every((x) => x === 0xFF);
		return n;
	};
	const pm = await c7.blankCount(s, "progmem", 0, 0x100000);
	assert.deepEqual([pm.sectors, pm.blank], [256, want(sim.progmem, 0, 0x100000)]);
	const dm = await c7.blankCount(s, "q128", 0, 0x200000);
	assert.deepEqual([dm.sectors, dm.blank], [512, want(r.q128, 0, 0x200000)]);
	let n = 0;
	const stopped = await c7.blankCount(s, "q128", 0, 0x200000, { stop: () => ++n > 3 });
	assert.equal(stopped.sectors, 3 * 16, "three windows, then stopped");
	assert.equal(await c7.blankCount(s, "q128", 0, 0x200000, { deadline: -1 }), null, "nothing counted past the deadline");
	// the stub still answers a read right after
	assert.ok(equal(await s.dump("progmem", 0, 0x2000), sim.progmem.subarray(0, 0x2000)));
});

test("a firmware memory read stopped for the stock file: the stub stays usable and the codec slot reads after it", async (t) => {
	const { r } = await radio("rfoundry");
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	const ac = new AbortController();
	await assert.rejects(s.dump("progmem", 0, 0x100000, { signal: ac.signal, progress: (d) => { if (d >= 0x20000) ac.abort(); } }), /stopped/);
	await s.drain();
	const lay = C.boards.dm1801pro;
	const slot = await s.dump("progmem", lay.slot[0], lay.slot[1]);
	assert.ok(equal(slot, r.progmem.subarray(lay.slot[0], lay.slot[1])), "the slot after the stop is the radio's");
});

test("trail of a cable radio run: the boot ROM load (an echoing cable), the choices, the codec decision", async (t) => {
	diag.reset();
	const debug = console.debug;
	console.debug = () => {};
	t.after(() => { console.debug = debug; });
	const { sim, r } = await radio("stock", { faults: { romEcho: true } });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: (l) => diag.note(l), cable: "CH340" });
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	diag.note(...crumbs.c7Check({ progmem: true, cal: true, q128: false }, { skipFirmware: false, firstInstall: true, how: "rom" }));
	const what = await c7.analyze(sim.progmem, sim.c, "dm1801pro");
	diag.note(...crumbs.c7Decision(await c7.decide(sim.c, "dm1801pro", { flashCodec: what.codec }), what, null));
	diag.note(...crumbs.c7Decision(null, { firmware: "stock", notRead: true }, null));
	const tr = diag.trail(200);
	assert.ok(tr.some((l) => /the cable echoes what the page sends; the echo is ignored/.test(l)));
	assert.ok(tr.some((l) => /cable radio check \{"progmem":true,"cal":true,"q128":false,"skipFirmware":false,"firstInstall":true,"how":"rom"\}/.test(l)));
	assert.ok(tr.some((l) => /cable radio codec decision \{"mode":"[a-z]+"/.test(l)));
	assert.ok(tr.some((l) => /cable radio codec decision \{"mode":null,"firmware":"stock","notRead":true,"file":false\}/.test(l)));
});

// The GD-88: SoC B (gd88b) runs SoC A's codec, packed as on A (board.toml [codec] from). The synthetic A file of
// fixtures.py gd88(): its profile with the synthetic file's hashes, so the page knows it as it knows the real one
const gx = json("gd88.json");
function gd88Data() {
	const fb = json("flash-boards.json");
	const c = fb.c7000;
	const a = c.profiles.find((p) => p.board === "gd88" && p.tag === gx.tag);
	Object.assign(a, { code_sha256: gx.code_sha256, tables_sha256: gx.tables_sha256, stock_file: { ...a.stock_file, sha256: gx.sha256 } });
	return { fb, c, a };
}

test("GD-88: B takes A's codec first, and B's window holds every A build's tables", () => {
	assert.deepEqual(C.boards.gd88b.codec_boards, ["gd88", "gd88b"]);
	assert.deepEqual(C.boards.gd88.codec_boards, ["gd88"]);
	assert.deepEqual(c7.codecDonors(C, "gd88b"), ["gd88"]);
	assert.deepEqual(C.boards.gd88b.tables, [0x18000B40, 0x18004324], "the union of A's and B's builds");
	assert.deepEqual(C.boards.gd88b.slot, C.boards.gd88.slot);
	assert.equal(C.boards.gd88b.run[0], C.boards.gd88.run[0]);
	const forB = c7.profilesFor(C, "gd88b");
	assert.ok(forB.some((p) => p.board === "gd88") && forB.some((p) => p.board === "gd88b"), "A's files and B's own");
	assert.ok(!c7.profilesFor(C, "gd88").some((p) => p.board === "gd88b"), "B's files never for A");
	for (const p of C.profiles.filter((p) => p.board === "gd88")) {
		const t = C.boards.gd88b.tables;
		assert.ok(t[0] <= p.tables_ram && p.tables_ram + p.tables_len <= t[1], `${p.name}: tables inside B's window`);
	}
});

test("GD-88: an A file gives B the slot it gives A, byte for byte, as hrc7000_codec.py does", async () => {
	const { c } = gd88Data();
	const file = bin("gd88a_stock.bin");
	const forA = await c7.codecFromFile(file, c, "gd88");
	const forB = await c7.codecFromFile(file, c, "gd88b");
	assert.equal(forB.profile.board, "gd88", "A's profile");
	const slotA = c7.slotBytes(c, "gd88", forA), slotB = c7.slotBytes(c, "gd88b", forB);
	assert.ok(equal(slotA, bin("gd88_slot.bin")), "A's slot as hrc7000_codec.py makes it");
	assert.ok(equal(slotB, bin("gd88b_slot.bin")) && equal(slotB, slotA), "B's slot: A's bytes");
	const parsed = await c7.parseSlot(c, "gd88b", slotA);
	assert.equal(parsed?.name, forA.profile.name, "A's slot is a valid slot for B, its codec known");
	assert.equal(await c7.parseSlot({ ...c, boards: { ...c.boards, gd88b: { ...c.boards.gd88b, tables: [0x18000B40, 0x18003B10] } } }, "gd88b", slotA),
		null, "B's old window (its own builds only) refuses A's tables");
});

test("GD-88: B is installed with the slot this browser kept from A's install, before B's own stock codec", async () => {
	const { c } = gd88Data();
	const slotA = bin("gd88_slot.bin");
	const own = { profile: c.profiles.find((p) => p.board === "gd88b") };
	const d = await c7.decide(c, "gd88b", { donorSlot: slotA, flashCodec: own });
	assert.equal(d.mode, "write");
	assert.equal(d.source, "first");
	assert.equal(d.tag, gx.tag);
	assert.ok(equal(d.slot, slotA), "written as A has it");
	assert.equal((await c7.decide(c, "gd88b", { slotInFlash: slotA, donorSlot: slotA })).mode, "keep", "a slot B already has stays");
	// a slot whose codec no profile knows (one practice mode left under A's name) is never taken
	const unknown = { ...c, profiles: c.profiles.filter((p) => p.board !== "gd88") };
	assert.equal(await c7.decide(unknown, "gd88b", { donorSlot: slotA }), null);
	assert.equal(await c7.decide(c, "gd88", { donorSlot: slotA }), null, "A takes no other board's slot");
});

test("GD-88: the A file picked for B is B's codec source, never B's original firmware", async () => {
	const { fb, c } = gd88Data();
	const file = bin("gd88a_stock.bin");
	const forB = await openVendorFile("B49E.D64.EOPSAB.021.bin", file, fb, "gd88b");
	assert.equal(forB.best?.match.board, "gd88b");
	assert.equal(forB.best.match.kind, "codec");
	assert.equal(forB.best.match.codecFrom, "gd88");
	assert.ok(equal(c7.slotBytes(c, "gd88b", forB.best.match.codec), bin("gd88b_slot.bin")));
	const forA = await openVendorFile("B49E.D64.EOPSAB.021.bin", file, fb, "gd88");
	assert.equal(forA.best?.match.board, "gd88");
	assert.equal(forA.best.match.codecFrom, undefined);
	assert.throws(() => vendorBundle({ id: "gd88b", name: "GD-88, receiver B", flash: { board: "gd88b" } }, forB.best, c), (e) => e.code === "unmapped",
		"A's firmware is never put back on B");
	assert.ok(hasC7Backup(vendorBundle({ id: "gd88", name: "GD-88", flash: { board: "gd88" } }, forA.best, c)), "but on A it is");
	const listed = explain.supportedFiles(fb, "gd88b").files;
	assert.ok(listed[0].startsWith("GD-88 A"), "B's list names A's files first");
});

test("protected regions: the stub refuses a write over one, a restore leaves it as the radio has it", async (t) => {
	const { sim, r } = await radio("rfoundry");
	t.after(() => r.stop());
	r.powerOn();
	await new Promise((ok) => setTimeout(ok, 800));
	const s = new Stub(r.stream, { log: quiet });
	await s.enterFromRFoundry(stubs.image);
	const cal = [{ mem: "progmem", start: 0x20000, end: 0x21000, what: "test (x.md 1)" },
		{ mem: "data", start: 0x1000, end: 0xC9000, what: "test (x.md 1)" }];
	await s.configure({ ...C.boards.dm1801pro.stub_board, protect: cal }, C.led);
	assert.deepEqual(s.protect, cal);
	const before = r.progmem.slice();
	const image = r.progmem.slice(0xC000, 0x4C000);
	image.fill(0x33, 0x13000, 0x16000);	// 0x1F000-0x22000: the protected sector and one each side
	const [start, data] = c7.target(sim.c, "dm1801pro", image, null);
	await assert.rejects(s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end }), /protected region/);
	assert.ok(equal(r.progmem, before), "nothing written");
	const states = new Map();
	const res = await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end, carve: true, onSector: (a, st) => states.set(a, st) });
	assert.deepEqual(res, { written: 3, same: 61 });
	assert.equal(states.get(0x20000), "kept");
	assert.ok(equal(r.progmem.subarray(0x20000, 0x21000), before.subarray(0x20000, 0x21000)), "the protected sector kept");
	assert.ok(equal(r.progmem.subarray(0x1F000, 0x20000), data.subarray(0x13000, 0x14000)));
	await assert.rejects(s.writeCmd("q128", Uint8Array.of(0x60), "chip erase", 1000), /protected regions/);
	await assert.rejects(s.writeCmd("q128", Uint8Array.of(0x20, 0x00, 0x7C, 0x00), "erase", 1000), /protected region/);
});

test("a program memory dump of this radio with no codec restores, but never gives a codec", async () => {
	const id = Object.keys(C.boards).find((b) => C.boards[b].bootloader_id);
	const radioInfo = { id, name: "Radio", flash: { board: id } };
	const fb = json("flash-boards.json");
	const dump = new Uint8Array(c7.totalSize(C, id)).fill(0xFF);
	dump.set(new TextEncoder().encode(C.boards[id].bootloader_id), 0x100);
	for (let i = C.app_start; i < C.app_start + 4096; i++) dump[i] = (i * 7) & 0xFF;
	const opened = await openVendorFile("DM32_progmem_backup.bin", dump, fb, id);
	assert.equal(opened.best?.match.kind, "progmem");
	assert.equal(opened.best.match.board, id);
	// the restore takes it as it is, and says nothing is known of its firmware
	assert.equal(explain.pickProblem(opened, id, { need: "key" }), null);
	const bundle = vendorBundle(radioInfo, opened.best, C);
	assert.equal(bundle.meta.firmware_now.kind, "unknown");
	assert.deepEqual(c7.restoreTarget(C, bundle.parts.get("c7000-progmem").data)[1], dump.subarray(C.app_start, C.app_end));
	// the codec step explains it (a dump, not "not the manufacturer's file")
	assert.equal(explain.pickProblem(opened, id).problem, "dump");
	assert.match(opened.files[0].match.why, /no codec/);
	// the notice offers it to the team for mapping (the backend takes a dump by its bootloader ID), as itself
	assert.ok(explain.OFFER.has("dump"));
	const offer = analysisCandidate(opened, fb, id);
	assert.equal(offer?.reason, "progmem-dump");
	assert.equal(offer.file.data, dump);
	assert.equal(analysisCandidate(await openVendorFile("d.bin", dump, fb, Object.keys(C.boards).find((b) => b !== id)), fb, id), null);
	// the log says what it was
	const [, got] = crumbs.filePicked({ name: "d.bin", size: dump.length, sha256: "ab" }, opened.best);
	assert.equal(got.match, "progmem");
	assert.equal(got.board, id);
	// another radio's bootloader, or a blank application area, is not one
	const other = Object.keys(C.boards).find((b) => b !== id);
	const asOther = await openVendorFile("d.bin", dump, fb, other);
	assert.equal(asOther.best, null);
	const blank = dump.slice();
	blank.fill(0xFF, C.app_start, C.app_start + 4096);
	const bo = await openVendorFile("d.bin", blank, fb, id);
	assert.equal(bo.best, null);
	assert.throws(() => vendorBundle(radioInfo, { path: "d.bin", data: blank, match: { kind: "key", board: id } }, C), (e) => e.code === "unmapped");
});

test("an unrecognized file as long as the radio's program memory is offered for mapping on every radio, never as a restore", async () => {
	const fb = json("flash-boards.json");
	for (const id of Object.keys(C.boards)) for (const sig of [false, true]) {
		const dump = new Uint8Array(c7.totalSize(C, id)).fill(0xA5);	// no bootloader ID this page knows
		if (sig) {	// a codec no profile describes
			new DataView(dump.buffer).setUint32(C.app_start + 0x2000, C.codec_sig[0], true);
			new DataView(dump.buffer).setUint32(C.app_start + 0x2004, C.codec_sig[1], true);
		}
		const opened = await openVendorFile("program-memory.bin", dump, fb, id);
		assert.equal(opened.best, null, "names no radio, so it never restores");
		assert.equal(explain.pickProblem(opened, id).problem, sig ? "unmapped" : "not-vendor");
		const offer = analysisCandidate(opened, fb, id);
		assert.equal(offer?.reason, "progmem-dump", id);
		assert.ok(offer.unsure, "the text says the page can't tell what it is");
		assert.equal(offer.file.data, dump, "sent whole");
		// cut short, another radio's, or RadioFoundry itself: nothing to map
		const not = async (edit) => { const d = dump.slice(); return analysisCandidate(await openVendorFile("d.bin", edit(d) || d, fb, id), fb, id); };
		const named = Object.entries(C.boards).find(([b, x]) => b !== id && x.bootloader_id)[1].bootloader_id;
		assert.equal(await not((d) => d.subarray(0, d.length - 4096)), null);
		assert.equal(await not((d) => void d.set(new TextEncoder().encode(named), 0x100)), null);
		assert.equal(await not((d) => void d.set(new TextEncoder().encode("RadioFoundry"), C.app_start + 0x400)), null);
	}
});

test("a pick nothing in which serves is logged with its problem and why, not as an empty record", async () => {
	const id = Object.keys(C.boards)[0];
	const fb = json("flash-boards.json");
	const junk = new Uint8Array(5000).fill(7);
	const opened = await openVendorFile("junk.bin", junk, fb, id);
	assert.equal(opened.best, null);
	const problem = explain.pickProblem(opened, id);
	const [, rec] = crumbs.filePicked({ name: "junk.bin", size: junk.length, sha256: "cd" }, { problem, why: whyNot(opened) });
	assert.equal(rec.problem, problem.problem);
	assert.ok(rec.problem);
	assert.ok(rec.why, "why the file was not taken");
	assert.match(rec.id, /^problem:/);
});

test("a whole data memory read is the board's own chip, not the usual 16 MB", () => {
	const usual = 0x1000000;
	assert.equal(c7.dataMemSize({ backup: { spi_size: 0x200000 } }, "q128", usual), 0x200000);
	assert.equal(c7.dataMemSize({ backup: { spi_size: 0 } }, "q128", usual), usual, "no SPI NOR listed");
	assert.equal(c7.dataMemSize({ backup: { spi_size: 0x200000 } }, "nand", 0x10000000), 0x10000000, "a NAND has its own size");
});

test("reconnect after a stop: waits as long as the CLI with growing pauses, and opens a closed port again", async () => {
	const fast = (st) => { st.drain = async () => true; return st; };
	// a loader that answers only after 2.5 s: three quick HELLOs used to give up first
	const slow = fast(new Stub({ buf: new Uint8Array(0), clear() {} }, { log: quiet }));
	const t0 = Date.now();
	let hellos = 0;
	slow.hello = async () => { hellos++; if (Date.now() - t0 < 2500) throw new StubError("no answer"); };
	await slow.reconnect();
	assert.ok(Date.now() - t0 >= 2500 && hellos < 10, `answered after ${Date.now() - t0} ms, ${hellos} HELLOs: pauses grow`);
	// the port went away (a USB adapter enumerated again): opened again through reopen, the HELLO goes to the new one
	const back = { buf: new Uint8Array(0), clear() {} };
	let closed = 0;
	const gone = fast(new Stub({ lost: true, buf: new Uint8Array(0), clear() {}, close: async () => { closed++; } }, { log: quiet,
		reopen: async () => back }));
	gone.hello = async () => { if (gone.s !== back) throw new DOMException("the device has been lost", "NetworkError"); };
	await gone.reconnect();
	assert.equal(gone.s, back, "the stream is the reopened port's");
	assert.equal(closed, 1, "the lost port was closed first");
	// nothing answers: the error after the budget, not before
	const dead = fast(new Stub({ buf: new Uint8Array(0), clear() {} }, { log: quiet }));
	dead.reconnectMs = 1200;
	dead.hello = async () => { throw new StubError("no answer"); };
	const t1 = Date.now();
	await assert.rejects(dead.reconnect(), /no answer/);
	assert.ok(Date.now() - t1 >= 900, "tried until the budget ran out");
});

test("reconnect with two cables of one kind: keeps the port where this radio's loader answers, closes the others", async () => {
	const port = (board) => ({ board, closed: 0, buf: new Uint8Array(0), clear() {}, async close() { this.closed++; } });
	const gone = Object.assign(port(1), { lost: true }), silent = port(null), other = port(2), back = port(1);
	const ports = [silent, other, back];
	const s = new Stub(gone, { log: quiet, reopen: async () => ports.shift() });
	s.drain = async () => true;
	s.configured = { id: 1 };
	s.hello = async () => {
		if (s.s.board === null || s.s.lost) throw new StubError("no answer");
		s.v6 = { board: s.s.board };
	};
	s.reconnectMs = 6000;
	await s.reconnect();
	assert.equal(s.s, back);
	assert.deepEqual([silent.closed, other.closed, back.closed], [1, 1, 0]);
});

test("committed on a board the boot ROM starts: two plain SPI reads (the first page, 8 bytes of the flag), no sector dump", async () => {
	const s = new Stub({ buf: new Uint8Array(0), clear() {} }, { log: quiet });
	s.romEntry = 0x1000C000;
	const reads = [];
	s.dump = async () => { throw new Error("a whole sector read for 8 bytes"); };
	s.spi = async (mem, tx, n) => {
		reads.push([mem, [...tx], n]);
		return n === 8 ? Uint8Array.of(0x74, 0x68, 0x64, 0x0C, 0x0C, 0xC0, 0x00, 0x10) : new Uint8Array(n).fill(0x12);
	};
	assert.equal(await s.committed(C.app_start), true);
	assert.deepEqual(reads[1], ["progmem", [0x03, 0, 0, 0], 8], "the flag's 8 bytes from address 0");
	assert.equal(reads.length, 2);
});

test("a missing header says whether the line was dead or carried something else", async () => {
	const s = { buf: new Uint8Array(0), clear() { this.buf = new Uint8Array(0); },
		take(n) { const r = this.buf.slice(0, n); this.buf = this.buf.slice(n); return r; }, async write() {} };
	const st = new Stub(s, { log: quiet });
	await assert.rejects(st.readFrame(5), (e) => e instanceof FrameError && /no or malformed frame header, nothing came$/.test(e.message));
	s.buf = new Uint8Array([0xA5, 0x5A, 1, 2, 3, 4, 5, 6]);
	await assert.rejects(st.readFrame(5), /no or malformed frame header, 8 bytes came: a5 5a 01 02 03 04$/);
	await assert.rejects(st.request(0x01, new Uint8Array(0), { retries: 0, timeout: 5 }), /\(no or malformed reply header, nothing came\)$/);
});

test("a read whose line stalls again and again, for longer than the first quiet wait: it goes on after a few tries", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88", clock: 36e6 });
	t.after(() => r.stop());
	const lines = [], s = await mainStub(r);
	s.log = (l) => lines.push(l);
	r.faults.stall = [3800, 900];	// two in one frame: the halves of the first half stall again
	const got = await s.dump("progmem", 0x1000, 0x4000);
	assert.ok(equal(got, r.progmem.subarray(0x1000, 0x4000)));
	assert.ok(lines.filter((l) => /resuming here/.test(l)).length <= 3, lines.join("\n"));
});

test("a read whose line goes silent in mid-frame: the late rest never passes for the next answer", async (t) => {
	const { r } = await radio("rfoundry", { rx2: true, board: "GD-88", clock: 36e6 });
	t.after(() => r.stop());
	const lines = [], s = await mainStub(r);
	s.log = (l) => lines.push(l);
	r.faults.stall = [2600];	// longer than a frame's time limit and the pause that once counted as quiet
	const got = await s.dump("progmem", 0x1000, 0x9000);
	assert.ok(equal(got, r.progmem.subarray(0x1000, 0x9000)));
	assert.equal(lines.filter((l) => /resuming here/.test(l)).length, 1, lines.join("\n"));
});
