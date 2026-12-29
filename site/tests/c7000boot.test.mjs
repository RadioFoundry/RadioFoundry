// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A cable radio the boot ROM starts directly (board.toml [flash.stub] rom_entry), against the simulated radio: the
// whole program memory backup, the codec from the radio's own flash, the install, the boot ROM's flag sector written
// last, an install interrupted before it, and the restore that puts the original firmware and its flag back. Run with
// site/tests/run.sh (fixtures from site/tests/fixtures.py).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { equal, le32, u32le, concat } from "../static/js/flasher/bytes.js";
import { Stub, StubError, stubImages, keepWriting, ROM_FLAG, romFlagSector } from "../static/js/flasher/stub.js";
import { Link, probe } from "../static/js/flasher/link.js";
import * as c7 from "../static/js/flasher/c7000.js";
import { FakeC7000, c7000Simulation, fakeC7000Options, STOCK_ENTRY } from "../static/js/flasher/fakec7000.js";
import { installWrite, restoreWrite, romEntry, startState, stubFor } from "../static/js/flasher/c7000ui.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const FB = json("flash-boards.json");
const C = FB.c7000;
const stubs = stubImages(json("c7000-stub.json"));
const radios = json("radios.json").radios;
const quiet = () => {};
const sleep = (ms) => new Promise((ok) => setTimeout(ok, ms));
// the boards the boot ROM starts directly, from the data: none named here
const DIRECT = Object.keys(C.boards).filter((id) => romEntry(C, id) !== null);

// The radio switched on with its original firmware, the stub loaded through the boot ROM and configured for the board
async function connect(t, id) {
	const radio = radios.find((r) => r.id === id);
	const sim = await c7000Simulation(C, id, 7000, radio);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200,
		...fakeC7000Options(radio, FB) });
	t.after(() => r.stop());
	assert.equal(r.firmware(), "stock", "the boot ROM starts the original firmware its flag names");
	const s = new Stub(r.stream, { log: quiet });
	s.size.progmem = c7.totalSize(C, id);
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load);
	await s.configure({ ...C.boards[id].stub_board, protect: C.boards[id].protect || [], rom_entry: romEntry(C, id) });
	return { sim, r, s, radio };
}

// An application image the page takes for RadioFoundry, with the codec decided from the radio's own flash
async function installData(sim, id, backup) {
	const what = await c7.analyze(backup, sim.c, id);
	assert.equal(what.firmware, "stock");
	assert.ok(what.codec, "the codec found in the radio's own program flash");
	const d = await c7.decide(sim.c, id, { flashCodec: what.codec });
	assert.equal(d.mode, "write");
	const image = sim.progmem.slice(0x20000, 0x60000);
	image.set(new TextEncoder().encode("RadioFoundry"), 0x2000);
	return { what, target: c7.target(sim.c, id, image, d.slot) };
}

const flagOf = (pm) => [[...pm.subarray(0, 4)], u32le(pm, 4)];

test("the data names a board the boot ROM starts directly, with its entry and its whole program flash size", () => {
	assert.ok(DIRECT.length > 0, "a rom_entry board in flash-boards.json");
	assert.deepEqual([...ROM_FLAG], [...Buffer.from(C.rom_flag, "hex")], "the flag bytes are stubtool's");
	for (const id of DIRECT) {
		assert.equal(C.boards[id].rom_entry, C.progmem_base + C.app_start, `${id}: RadioFoundry's entry is the application's start`);
		assert.ok(c7.totalSize(C, id) >= C.progmem_size, id);
	}
	const flag = romFlagSector(new Uint8Array(4096).fill(0x11), 0x0300C000);
	assert.deepEqual([...flag.subarray(0, 9)], [0x74, 0x68, 0x64, 0x0C, 0x00, 0xC0, 0x00, 0x03, 0xFF], "a sector without the flag: flag, entry, 0xFF");
	const kept = romFlagSector(concat(ROM_FLAG, le32(STOCK_ENTRY), new Uint8Array(4088).fill(0x22)), 0x0300C000);
	assert.equal(u32le(kept, 4), 0x0300C000);
	assert.ok(kept.subarray(8).every((b) => b === 0x22), "a sector with the flag keeps the rest");
});

for (const id of DIRECT) {
	test(`${id}: whole backup, codec from the radio, install, the flag sector before the start sector naming the entry, restart`, async (t) => {
		const { sim, r, s } = await connect(t, id);
		const backup = await s.dump("progmem", 0, c7.totalSize(C, id));
		assert.equal(backup.length, c7.totalSize(C, id), "the whole program flash is read");
		assert.ok(equal(backup, sim.progmem), "read exactly");
		const { what, target: [start, data] } = await installData(sim, id, backup);
		const real = C.profiles.find((p) => p.board === id);
		if (real) assert.equal(what.codec.profile.name, `simulated ${real.name}`, "the board's own codec profile");
		const states = new Map(), order = [];
		const res = await installWrite(s, sim.c, id, start, data, (a, st) => {
			states.set(a, st);
			if (st === "written") order.push(a);
		});
		const entry = C.boards[id].rom_entry;
		assert.deepEqual(flagOf(r.progmem), [[...ROM_FLAG], entry], "the flag names RadioFoundry's entry");
		assert.ok(equal(r.progmem.subarray(8, 4096), sim.progmem.subarray(8, 4096)), "the rest of the flag sector kept");
		assert.ok(equal(r.progmem.subarray(4096, C.app_start), sim.progmem.subarray(4096, C.app_start)), "nothing else below the application written");
		assert.ok(equal(r.progmem.subarray(C.app_start, C.app_start + data.length), data), "application and codec slot written");
		assert.ok(equal(r.progmem.subarray(C.app_end), sim.progmem.subarray(C.app_end)), "nothing past the application area written");
		assert.equal(order.at(-1), C.app_start, "the start sector is the last written");
		assert.equal(order.at(-2), 0, "the flag sector goes in just before it, while the start sector is blank");
		assert.equal(states.get(0), "written");
		assert.equal(res.written, order.length);
		const seen = new Map();
		const again = await installWrite(s, sim.c, id, start, data, (a, st) => seen.set(a, st));
		assert.equal(again.written, 0, "the same install again writes nothing, the flag included");
		assert.equal(seen.get(0), "same", "the map shows the flag sector unchanged, not still to write");
		assert.equal(startState(C, id, 0), "todo", "the flag sector is written, so it isn't drawn as never written");
		assert.equal(startState(C, id, C.sector), "boot");
		assert.equal(startState(C, id, C.app_start), "");
		await s.resetChip();
		await sleep(1500);
		assert.equal(r.firmware(), "rfoundry", "the boot ROM now starts RadioFoundry");
		const p = await probe(new Link(r.stream));
		assert.ok(p, "RadioFoundry answers after the restart");
	});

	test(`${id}: an install stopped at the flag sector reads uncommitted, so nothing restarts the radio; run again, it completes`, async (t) => {
		const { sim, r, s } = await connect(t, id);
		const backup = await s.dump("progmem", 0, c7.totalSize(C, id));
		const { target: [start, data] } = await installData(sim, id, backup);
		// the cable pulled as the flag sector would go out: every application sector is in place, verified
		const writeSector = s.writeSector.bind(s);
		s.writeSector = async (addr, sec) => {
			if (addr === 0) throw new StubError("the cable was pulled");
			return writeSector(addr, sec);
		};
		await assert.rejects(installWrite(s, sim.c, id, start, data), /cable was pulled/);
		assert.deepEqual(flagOf(r.progmem), [[...ROM_FLAG], STOCK_ENTRY], "the flag still names the original firmware");
		assert.equal(await s.committed(C.app_start), false, "the start sector is still blank: the radio reads uncommitted");
		assert.ok(s.mayBeIncomplete());
		let reset = 0;
		const resetChip = s.resetChip.bind(s);
		s.resetChip = async () => { reset++; };
		await assert.rejects(s.restartFirmware(C.app_start), (e) => e.refusal === true);
		assert.equal(reset, 0, "no restart into the original firmware over a half-installed application");
		s.resetChip = resetChip;
		s.writeSector = writeSector;
		const res = await installWrite(s, sim.c, id, start, data);
		assert.equal(res.written, 2, "the flag sector, then the start sector");
		assert.equal(u32le(r.progmem, 4), C.boards[id].rom_entry);
		assert.equal(await s.committed(C.app_start), true);
	});

	test(`${id}: the "may be incomplete" fact from attach to restart, and the flag sector's plan, range and commit`, async (t) => {
		const { sim, r, s } = await connect(t, id);
		const backup = await s.dump("progmem", 0, c7.totalSize(C, id));
		const { target: [start, data] } = await installData(sim, id, backup);
		const entry = C.boards[id].rom_entry;
		r.progmem.fill(0x5A, 8, 4096);	// bytes past the flag that only the first plan's read still has after a drop
		// a radio never installed: the original firmware's flag counts as complete
		await s.readState(C.app_start);
		assert.ok(!s.mayBeIncomplete(), "the original firmware's flag names its own entry: complete");
		assert.equal(await s.committed(C.app_start), true);
		// a stop an earlier visit left (the start sector blank) is read before the id check can fail
		const startSector = r.progmem.slice(C.app_start, C.app_start + 4096);
		r.progmem.fill(0xFF, C.app_start, C.app_start + 4096);
		const checkId = s.checkId;
		s.checkId = async () => { throw new StubError("the id read failed"); };
		await assert.rejects(installWrite(s, sim.c, id, start, data), /id read failed/);
		assert.ok(s.mayBeIncomplete(), "read before the id check");
		s.checkId = checkId;
		r.progmem.set(startSector, C.app_start);
		s.touched = false;
		// the flag sector's range refused before the link check and any erase
		const protect = s.protect, before = r.progmem.slice();
		let linked = 0;
		const checkLink = s.checkLink.bind(s);
		s.checkLink = async () => { linked++; return checkLink(); };
		s.protect = [...protect, { mem: "progmem", start: 0, end: 4096, what: "test" }];
		await assert.rejects(installWrite(s, sim.c, id, start, data), (e) => e.refusal === true);
		assert.ok(equal(r.progmem, before) && linked === 0, "nothing sent past the reads");
		s.protect = protect;
		// a drop between sector 0's erase and its program: the rerun keeps the first plan's bytes past the flag
		const writeSector = s.writeSector.bind(s);
		s.writeSector = async (addr, sec) => {
			if (addr === 0) {
				r.progmem.fill(0xFF, 0, 4096);
				throw new StubError("the cable was pulled");
			}
			return writeSector(addr, sec);
		};
		await assert.rejects(installWrite(s, sim.c, id, start, data), /cable was pulled/);
		s.writeSector = writeSector;
		await installWrite(s, sim.c, id, start, data);
		assert.ok(r.progmem.subarray(8, 4096).every((b) => b === 0x5A), "the rest of the flag sector kept across the rerun");
		assert.ok(!s.mayBeIncomplete(), "the commit written and verified: complete again");
		// a restart whose read fails after a verified install: still complete, nothing sent
		const spi = s.spi.bind(s);
		s.resetSent = true;
		s.spi = async () => { throw new StubError("no clean reply"); };	// committed()'s reads are plain SPI reads
		await assert.rejects(s.restartFirmware(C.app_start), /no clean reply/);
		assert.ok(!s.mayBeIncomplete() && !s.resetSent, "a failed restart read: no 'no firmware', and no reset said to be sent");
		await assert.rejects(s.readState(C.app_start), /no clean reply/);
		assert.ok(!s.mayBeIncomplete(), "a state read that fails with nothing erased: not 'may be incomplete'");
		s.spi = spi;
		// a restore of the original firmware: its flag names its own entry, and the radio is complete
		r.progmem.set(le32(STOCK_ENTRY), 4);
		assert.equal(await s.committed(C.app_start), true, "a flag naming another entry counts");
		// no flag at all: the boot ROM starts nothing, so no restart
		r.progmem.fill(0xFF, 0, 8);
		await assert.rejects(s.restartFirmware(C.app_start), (e) => e.refusal === true);
		r.progmem.set(concat(ROM_FLAG, le32(STOCK_ENTRY)), 0);
		// a restore that keeps the start sector (carve over it): the flag still goes in, last, and is counted
		const states = new Map();
		s.protect = [...protect, { mem: "progmem", start: C.app_start, end: C.app_start + 4096, what: "test" }];
		const res = await s.writeProgram(data, start, { appStart: C.app_start, appEnd: C.app_end, carve: true,
			onSector: (a, st) => states.set(a, st), romFlag: async () => romFlagSector(await s.dump("progmem", 0, 4096), entry) });
		s.protect = protect;
		assert.equal(u32le(r.progmem, 4), entry, "the flag names the entry");
		assert.equal(states.get(0), "written");
		assert.equal(res.written, 1, "the flag counted");
		assert.equal(await s.committed(C.app_start), true);
	});

	test(`${id}: the restore of the whole backup puts the original firmware and its flag back; a backup without the flag is refused`, async (t) => {
		const { sim, r, s } = await connect(t, id);
		const backup = await s.dump("progmem", 0, c7.totalSize(C, id));
		const { target: [start, data] } = await installData(sim, id, backup);
		await installWrite(s, sim.c, id, start, data);
		assert.equal(u32le(r.progmem, 4), C.boards[id].rom_entry);
		// not a whole backup of this radio: no flag at 0 (a file laid out from the application start)
		const before = r.progmem.slice();
		const flagless = backup.slice();
		flagless.fill(0xFF, 0, 4096);
		await assert.rejects(restoreWrite(s, sim.c, id, flagless), /no_rom_flag|start-up flag/);
		// the radio's flash below the application differs from the backup's: nothing writes there, so nothing is written
		const other = backup.slice();
		other[0x2000] ^= 0x01;
		await assert.rejects(restoreWrite(s, sim.c, id, other), /boot_differs|start-up area differs/);
		assert.ok(equal(r.progmem, before), "a refused restore wrote nothing");
		const states = new Map();
		const res = await restoreWrite(s, sim.c, id, backup, (a, st) => states.set(a, st));
		assert.ok(res.written > 1);
		assert.equal(states.get(0), "written");
		assert.ok(equal(r.progmem, sim.progmem), "the whole program flash is the backup's again");
		assert.deepEqual(flagOf(r.progmem), [[...ROM_FLAG], STOCK_ENTRY]);
		r.fwKind = null;
		assert.equal(r.firmware(), "stock", "the boot ROM starts the original firmware again");
	});
}

test("keepWriting: a drop in a rerun's reads, before that run's own erase, is tried again", async () => {
	let runs = 0;
	const stub = { runWrote: false, mayBeIncomplete: () => true, reconnect: async () => {} };
	const r = await keepWriting(stub, async () => {
		runs++;
		if (runs === 1) {
			stub.runWrote = true;
			throw new DOMException("the cable was pulled after the erase", "NetworkError");
		}
		if (runs === 2) throw new DOMException("the cable was pulled during the rerun's reads", "NetworkError");
		return { written: 1, same: 0 };
	});
	assert.equal(runs, 3);
	assert.equal(r.written, 1);
});

test("a board with a bootloader: the install never writes below the application, a restore never asks for a flag", async (t) => {
	const id = Object.keys(C.boards).find((b) => romEntry(C, b) === null && C.boards[b].bootloader_id);
	assert.ok(id);
	const radio = radios.find((x) => x.id === id);
	const sim = await c7000Simulation(C, id, 7000, radio);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200 });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	s.size.progmem = c7.totalSize(C, id);
	setTimeout(() => r.powerOn(), 50);
	await s.waitForRom(5000);
	await s.loadThroughRom(stubs.image, stubs.load);
	await s.configure(C.boards[id].stub_board);
	const backup = await s.dump("progmem", 0, c7.totalSize(C, id));
	const { target: [start, data] } = await installData(sim, id, backup);
	await installWrite(s, sim.c, id, start, data);
	assert.ok(equal(r.progmem.subarray(0, C.app_start), sim.progmem.subarray(0, C.app_start)), "the bootloader untouched");
	await restoreWrite(s, sim.c, id, backup);
	assert.ok(equal(r.progmem.subarray(0, C.app_end), sim.progmem.subarray(0, C.app_end)));
});

// Field (#1802): a radio switched off greeted on power it drew through the cable and restarted at the first block. The
// restart is its own error, the bytes after the new greeting are kept, and once the radio is switched on the wait
// that answers that greeting loads the stub
test("a boot ROM that restarts during the load is a rom-restarted error; the radio switched on then takes the stub", async (t) => {
	const id = Object.keys(C.boards).find((b) => romEntry(C, b) === null);
	const r = new FakeC7000({ progmem: new Uint8Array(0x100000).fill(0xFF), dataSize: 0x200000, speed: 200, romWindow: 400, bootTime: 200 });
	t.after(() => r.stop());
	const s = new Stub(r.stream, { log: quiet });
	r.poweredByCable();
	const { answered } = await s.waitForRom(5000, { repeat: 30 });
	assert.ok(answered);
	await assert.rejects(s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load, quiet, { answered }), (e) => e.code === "rom-restarted");
	assert.equal(r.state, "rom", "the ROM greeted again");
	setTimeout(() => r.powerOn(), 20);
	let greeted = true, loaded = false;
	for (let i = 0; i < 10 && !loaded; i++) {
		const w = await s.waitForRom(5000, { repeat: 30, greeted });
		try {
			await s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load, quiet, w);
			loaded = true;
		} catch (e) {
			assert.equal(e.code, "rom-restarted");
			greeted = true;
		}
	}
	assert.ok(loaded, "the stub loaded once the radio was on");
	assert.equal(r.state, "stub");
});

// It took an answer before it restarted, so a sign-off after the new greeting is no fault of the cable (rom-deaf)
test("a boot ROM that restarts during the load and then gives up: the wait goes on to its next greeting", async () => {
	const id = Object.keys(C.boards).find((b) => romEntry(C, b) === null);
	const HELLO = [0x02, 0x24, 0x00, 0x03], SIGN_OFF = [0x00, 0x10, 0x00, 0x03];
	// at: the restart comes at the first block, or in the wait for a quiet line before it
	for (const at of ["block", "quiet"]) {
		const stream = { buf: new Uint8Array(0), blocks: 0, clear() { this.buf = new Uint8Array(0); },
			take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
			async write(b) { if (at === "block" && b.length > 64 && !this.blocks++) restart(5); } };
		const say = (b, ms) => setTimeout(() => { stream.buf = concat(stream.buf, Uint8Array.from(b)); }, ms);
		const restart = (ms) => { say(HELLO, ms); say(SIGN_OFF, ms + 48); };
		const s = new Stub(stream, { log: quiet });
		say(HELLO, 20);
		const w = await s.waitForRom(3000, { repeat: 30 });
		if (at === "quiet") restart(20);
		await assert.rejects(s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load, quiet, w), (e) => e.code === "rom-restarted", at);
		say(HELLO, 600);
		assert.deepEqual(await s.waitForRom(3000, { repeat: 30, greeted: true }), { answered: true }, at);
	}
});

// The BL2 of a radio's second chip offers the handshake again and again until the answer reaches it, unlike the boot ROM,
// which greets once. Over a slow cable more greetings are on their way when the page answers the first: no restart
test("a BL2 whose further greetings arrive after the answer still takes the stub", async () => {
	const id = Object.keys(C.boards).find((b) => romEntry(C, b) === null);
	for (const delay of [5, 40, 70]) {	// ms each way
		let answered = false, loaded = 0;
		const say = (b) => setTimeout(() => { stream.buf = concat(stream.buf, Uint8Array.from(b)); }, delay);
		const stream = { buf: new Uint8Array(0), clear() { this.buf = new Uint8Array(0); },
			take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
			async write(b) {
				setTimeout(() => {
					if (b[1] === 0x14) answered = true;
					else if (answered) { loaded++; say([0x02, 0x05, 0x00, 0x03]); }
				}, delay);
			} };
		const s = new Stub(stream, { log: quiet });
		s.helloWithin = async () => {};		// the stub's own answer is not what this is about
		const offer = () => { if (!answered) { say([0x02, 0x24, 0x00, 0x03]); setTimeout(offer, 50); } };
		offer();
		const w = await s.waitForRom(3000);
		assert.deepEqual(w, { answered: false });
		await s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load, quiet, w);
		assert.ok(loaded > 10, `${delay} ms`);
	}
});

// After the first acknowledgement no greeting is left on its way: one that comes then is a restart, whichever way the
// first greeting was answered
test("a greeting after the first block is a restart, with the answer sent ahead or not", async () => {
	const id = Object.keys(C.boards).find((b) => romEntry(C, b) === null);
	for (const answered of [false, true]) {
		let blocks = 0;
		const say = (b) => setTimeout(() => { stream.buf = concat(stream.buf, Uint8Array.from(b)); }, 5);
		const stream = { buf: new Uint8Array(0), clear() { this.buf = new Uint8Array(0); },
			take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; },
			async write(b) { if (b.length > 64) say(++blocks < 3 ? [0x02, 0x05, 0x00, 0x03] : [0x02, 0x24, 0x00, 0x03]); } };
		const s = new Stub(stream, { log: quiet });
		await assert.rejects(s.loadThroughRom(stubFor(C, id, stubs.image), stubs.load, quiet, { answered }), (e) => e.code === "rom-restarted");
		assert.equal(blocks, 3, "not sent again");
	}
});
