// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32F4 stub route (f4stub.js) against the simulated radio (fake.js): the hand-over from RadioFoundry, the board record
// (CONFIG, protocol 4) and its echo, an install in the interlock's order, the MD-380's sectors, a board with other SPI wiring (f4stub.py's test profile), a shared
// sector, a cable pulled halfway, the link check before the first erase and an install carried on through the loader,
// SPI flash writes, and backups through the loader (readers.js). The records and the
// HELLO layout are checked against stub/f4stub.py's (f4-vectors.json from fixtures.py). Run with
// site/tests/run.sh, or: node --test site/tests/

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { crc32, equal, fromHex, toHex } from "../static/js/flasher/bytes.js";
import { FakeRadio, simulation, randomBytes, rng } from "../static/js/flasher/fake.js";
import { F4Stub, f4Image, f4StubHeader, gd32Sectors, at32Sectors, HDR, APP_BASE, GD32_MAGIC, AT32_MAGIC, MEM_SPI, OP, GFX, SCREEN_FACTORY, gfxText, TARGETS, registerShort, withCodec } from "../static/js/flasher/f4stub.js";
import { codecSegments, describedCodec, readCodec } from "../static/js/flasher/codecsave.js";
import { OK, Stub, StubError, UncommittedError, keepWriting } from "../static/js/flasher/stub.js";
import { CableError, Link, frame, parseFrames, probe } from "../static/js/flasher/link.js";
import { readRadio } from "../static/js/flasher/backup.js";
import { f4LoaderReader } from "../static/js/flasher/readers.js";
import { openPage } from "./flasherpage.mjs";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const fb = json("flash-boards.json");
const stubJson = json("f4-stub.json");
const vectors = json("f4-vectors.json");
// the registry's boards and f4stub.py's test profile, a board with other SPI wiring than any of them
const boards = { ...fb.f4stub.boards, [vectors.test_board.id]: vectors.test_board };
const OTHER = vectors.test_board.id;
// the boards the fake radio simulates (fake.js: the STM32F4 stub); the GD32F30x and AT32F43x stubs have their own small
// simulation below
const f4Boards = Object.keys(fb.f4stub.boards).filter((id) => fb.f4stub.boards[id].target === "stm32f4");
const image = f4Image(stubJson);
const quiet = () => {};
const at = (radio, addr, n) => radio.flash.subarray(addr - 0x08000000, addr - 0x08000000 + n);

// An application image: a RAM stack pointer first (the bootloader checks it), then firmware-like bytes
function app(seed, size) {
	const d = randomBytes(rng(seed), size).map((b) => (b < 90 ? b : 0));
	d.set([0xFC, 0xFF, 0x01, 0x20], 0);	// 0x2001FFFC, as RadioFoundry's
	return d;
}

async function running(boardId = "dm1701", opts = {}) {
	const sim = await simulation(fb, boardId, 7);
	const radio = new FakeRadio(sim, { state: "rfoundry", spiSize: 0x200000, ...opts });
	radio.flash.set(app(1, 0x30000), APP_BASE - 0x08000000);	// a RadioFoundry already installed
	return { sim, radio };
}

// The hand-over, then the radio's board record as the install step sends it (configure: false leaves it out)
async function enter(radio, { board = radio.board.id, configure = true } = {}) {
	const s = new F4Stub(radio.serialStream(), { log: quiet, reopen: async () => radio.serialStream(), board: boards[board] });
	await s.enterFromRFoundry(image, () => {}, { entry: stubJson.run });
	if (configure) await s.configure();
	return s;
}

test("the embedded stub matches its checksum", async () => {
	const { createHash } = await import("node:crypto");
	assert.equal(createHash("sha256").update(image).digest("hex"), stubJson.sha256);
	assert.ok(image.length < 8192, "fits RadioFoundry's staging buffer");
	// The page serves stub/f4stub.py's image (site/rfoundrysite/repo.py), never a copy of its own: one whose header says it
	// feeds the IWDG, which a watchdog build of RadioFoundry insists on (docs/spec/watchdog.md 3.1)
	const h = f4StubHeader(image);
	assert.ok(h, "the stub has its image header");
	assert.ok(h.version >= HDR.VERSION_FEEDS_IWDG && (h.flags & HDR.FLAG_FEEDS_IWDG) && h.feedsIwdg, "the header says it feeds the IWDG");
	const old = image.slice();
	old.fill(0, HDR.OFFSET, HDR.OFFSET + 4);
	assert.equal(f4StubHeader(old), null, "no magic: no header");
	// The page's numbers are f4stub_header.h's (the one definition the stub and RadioFoundry share)
	const src = readFileSync("stub/stm32f4/f4stub_header.h", "utf8");
	const def = (n) => Number(new RegExp(`#define\\s+F4STUB_${n}\\s+(0x[0-9A-Fa-f]+|\\d+)u`).exec(src)[1]);
	for (const [k, n] of [["OFFSET", "HDR_OFFSET"], ["MAGIC", "HDR_MAGIC"], ["LAYOUT", "HDR_LAYOUT"], ["SIZE", "HDR_SIZE"],
		["VERSION_FEEDS_IWDG", "VERSION_FEEDS_IWDG"], ["FLAG_FEEDS_IWDG", "FLAG_FEEDS_IWDG"]])
		assert.equal(HDR[k], def(n), `HDR.${k} matches F4STUB_${n}`);
});

test("hand-over: the stub adopts RadioFoundry's port, or comes back on a new one", async () => {
	for (const adopt of [true, false]) {
		const { radio } = await running("dm1701", { adopt });
		const s = await enter(radio);
		assert.equal(s.info.flashKb, 1024);
		assert.equal(s.info.spiSize, 0x200000);
		assert.equal(s.info.adopted, adopt);
		assert.deepEqual(radio.events, ["stub (from RadioFoundry)"]);
	}
});

test("a build without stub entry is refused before anything is sent", async () => {
	const { radio } = await running("dm1701", { stubEntry: false });
	await assert.rejects(enter(radio), /CONFIG_STUB_ENTRY/);
	assert.equal(radio.mode, "normal");
});

test("DM-1701 install: sector 3 erased first and committed last, codec sectors untouched, then RadioFoundry starts", async () => {
	const { sim, radio } = await running();
	const owned = fb.f4stub.boards.dm1701.owned;
	const codecBefore = sim.codecSegments.map(([a, d]) => crc32(at(radio, a, d.length)));
	const s = await enter(radio);
	const segs = [[APP_BASE, app(2, 0x48000)]];
	const r = await s.writeImage(owned, segs);
	assert.equal(radio.events[1], "erase 3", "sector 3 first");
	assert.ok(!radio.events.some((e) => /^erase (0|1|2|10|11)$/.test(e)), "bootloader and codec sectors never erased");
	assert.ok(r.written >= 3);
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
	assert.ok(!s.mayBeIncomplete(), "the commit word written and verified: complete again");
	assert.equal(s.planned.size, 0, "a committed install leaves no plan for the next one");
	assert.ok(at(radio, APP_BASE + 0x48000, 0x1000).every((b) => b === 0xFF), "the old image's tail is gone");
	assert.deepEqual(sim.codecSegments.map(([a, d]) => crc32(at(radio, a, d.length))), codecBefore);
	await s.resetChip();
	assert.equal(radio.mode, "normal");
	assert.equal(radio.running, "rfoundry");
	// the same image again: nothing written
	const s2 = await enter(radio);
	assert.deepEqual(await s2.writeImage(owned, segs), { written: 0, same: r.written + r.same });
});

test("DRAW: a board without a BL2 draws nothing", async () => {
	const { radio } = await running();
	const s = await enter(radio);
	await s.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(2, 0x48000)]]);
	assert.deepEqual(radio.draws, []);
});

test("MD-380: sectors 3-10 are the application's, the codec sector stays as it is", async () => {
	const { sim, radio } = await running("md380");
	const owned = fb.f4stub.boards.md380.owned;
	assert.deepEqual(owned, [[APP_BASE, 0x080E0000]]);
	assert.deepEqual(fb.f4stub.boards.md380.codec, [0x080E0000, 0x08100000]);
	const s = await enter(radio);
	const codec = at(radio, 0x080E0000, 0x20000).slice();
	const kept = [];
	await s.writeImage(owned, [[APP_BASE, app(4, 0xC0000)]], { onKept: async (sec) => kept.push(sec) });
	assert.equal(kept.length, 0, "no sector shared with the codec");
	assert.ok(equal(at(radio, APP_BASE, 0xC0000), app(4, 0xC0000)));
	assert.ok(!radio.events.includes("erase 11"));
	assert.ok(equal(at(radio, 0x080E0000, 0x20000), codec), "sector 11 unchanged");
	for (const [a, d] of sim.codecSegments) assert.ok(equal(at(radio, a, d.length), d));
});

// A radio whose codec is where an earlier release put it (fake.js "rfoundry-former"), partly in what is now the
// application's flash: a plain build is refused before anything is erased (the descriptor names the windows), and the
// build merged with the codec, moved from the copy read back first (codecsave.js), writes it where it goes now
test("a codec in an earlier layout: a plain build is refused before any erase, the merged one moves it", async () => {
	for (const id of Object.keys(fb.f4stub.boards).filter((b) => fb.boards[b].codec.former?.length)) {
		const sim = await simulation(fb, id, 7);
		const radio = new FakeRadio(sim, { state: "rfoundry-former", spiSize: 0x200000 });
		radio.flash.set(app(1, 0x30000), APP_BASE - 0x08000000);
		assert.equal(radio.codecReport(), sim.profile.former[0].codec_profile, id);
		const { owned, codec: codecFlash } = fb.f4stub.boards[id];
		const img = app(4, 0x50000);
		const s = await enter(radio);
		await assert.rejects(s.writeImage(owned, [[APP_BASE, img]]), (e) => /hold the radio's codec/.test(e.message) && e.codecGuard === true, id);
		assert.ok(!radio.events.some((e) => e.startsWith("erase")), `${id}: nothing erased`);
		const copy = await readCodec({ readMem: async (a, n) => at(radio, a, n).slice() }, sim.board, sim.fb);
		const codec = await codecSegments(copy.profile, copy.segments, sim.fb);
		assert.deepEqual(codec, sim.codecSegments, id);
		assert.throws(() => withCodec([[APP_BASE, img]], [[codecFlash[0] - 4, new Uint8Array(8)]], codecFlash), StubError);
		const r = await s.writeImage(owned, withCodec([[APP_BASE, img]], codec, codecFlash));
		assert.ok(r.written > 0);
		assert.equal(radio.events[1], "erase 3", "sector 3 first");
		assert.ok(equal(at(radio, APP_BASE, img.length), img), id);
		for (const [a, d] of sim.codecSegments) assert.ok(equal(at(radio, a, d.length), d), `${id} ${a}`);
		assert.equal(radio.codecReport(), sim.board.codec.id, id);
		await s.resetChip();
		// the next plain build leaves the codec alone
		const s2 = await enter(radio);
		await s2.writeImage(owned, [[APP_BASE, app(6, 0x50000)]]);
		assert.equal(radio.codecReport(), sim.board.codec.id, id);
	}
});

test("a sector shared with other data: a copy is handed out first and the other bytes stay", async () => {
	// No radio has one since the codec moved; the rule stays for one that does
	const { radio } = await running("md380");
	const owned = [[APP_BASE, 0x08050C44]];
	const s = await enter(radio);
	const sec6 = at(radio, 0x08040000, 0x20000).slice();
	const kept = [];
	await s.writeImage(owned, [[APP_BASE, app(4, 0x44000)]], { onKept: async (sec) => kept.push(sec) });
	assert.equal(kept.length, 1);
	assert.equal(kept[0].index, 6);
	assert.ok(equal(kept[0].kept, sec6), "the copy is sector 6 as it was");
	assert.ok(equal(at(radio, 0x08050C44, 0x08060000 - 0x08050C44), sec6.subarray(0x10C44)), "the rest of sector 6 is unchanged");
});

test("images outside the owned flash, or without a stack pointer, are refused before anything is erased", async () => {
	const { radio } = await running();
	const s = await enter(radio);
	const owned = fb.f4stub.boards.dm1701.owned;
	await assert.rejects(s.writeImage(owned, [[APP_BASE, app(5, 0xB8000)]]), /outside the flash the firmware owns/);
	await assert.rejects(s.writeImage(owned, [[APP_BASE, app(5, 0x1000)], [0x080C0000, app(5, 0x1000)]]), /outside the flash the firmware owns/);
	await assert.rejects(s.writeImage(owned, [[APP_BASE, new Uint8Array(0x1000)]]), /stack pointer/);
	assert.ok(!radio.events.some((e) => e.startsWith("erase")));
});

test("a cable pulled halfway leaves the radio in its bootloader, and a second run finishes the job", async () => {
	const { radio } = await running("dm1701", { cutAfter: 30 });
	const owned = fb.f4stub.boards.dm1701.owned;
	const segs = [[APP_BASE, app(6, 0x48000)]];
	const s = await enter(radio);
	await assert.rejects(s.writeImage(owned, segs));
	radio.cutAfter = null;
	radio.powerOn();
	assert.equal(radio.mode, "bootloader", "nothing committed: the bootloader stays in DFU");
	// the bootloader route would finish it; here RadioFoundry's image is put back by hand and the stub runs again
	radio.flash.set(app(1, 0x30000), APP_BASE - 0x08000000);
	radio.powerOn();
	const s2 = await enter(radio);
	const word = radio.flash.slice(APP_BASE - 0x08000000, APP_BASE - 0x08000000 + 4);
	radio.flash.fill(0xFF, APP_BASE - 0x08000000, APP_BASE - 0x08000000 + 4);	// uncommitted again
	const checkChip = s2.checkChip;
	s2.checkChip = () => { throw new Error("the chip check failed"); };
	await assert.rejects(s2.writeImage(owned, segs), /chip check failed/);
	assert.ok(s2.mayBeIncomplete(), "the state is read before any step that can fail");
	s2.checkChip = checkChip;
	radio.flash.set(word, APP_BASE - 0x08000000);
	await s2.writeImage(owned, segs);
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
});

test("the link check before the first erase: a damaged frame stops the install with nothing erased or written", async () => {
	const { radio } = await running("dm1701");
	const owned = fb.f4stub.boards.dm1701.owned;
	const before = radio.flash.slice();
	const s = await enter(radio);
	radio.probeDamage = 1;
	s.touched = true;	// what an earlier run believed: the commit word is read again at the start of this one
	await assert.rejects(keepWriting(s, () => s.writeImage(owned, [[APP_BASE, app(6, 0x48000)]])),
		(e) => e instanceof CableError && e.code === "unreliable" && /nothing was erased or written/.test(e.message));
	assert.ok(equal(radio.flash, before), "the radio's flash is as it was");
	assert.equal(s.touched, false);
	assert.equal(radio.programs, 0);
});

// The radio's own USB port as a browser on macOS has it (f4stub.js PIECE): the port's input queue holds 1024 bytes, every
// 0xFF takes two, and what a reply has past that is lost
function ownUsb(s, sent = []) {
	const stream = s.s, write = stream.write.bind(stream);
	stream.port = { getInfo: () => ({ usbVendorId: 0x1FC9, usbProductId: 0x0094 }) };
	s.readExact = async (n) => stream.take(n);	// a reply cut short is known at once, without its time
	s.drain = async () => { stream.clear(); return true; };
	stream.write = async (f) => {
		stream.clear();
		await write(f);
		sent.push(f[1]);
		let k = 0;
		for (let room = 1024; k < stream.buf.length && (room -= stream.buf[k] === 0xFF ? 2 : 1) >= 0;) k++;
		stream.buf = stream.buf.slice(0, k);
	};
	return sent;
}

test("the radio's own USB port in a browser that cuts long replies: the install and every read go through in short ones", async () => {
	const owned = fb.f4stub.boards.dm1701.owned, segs = [[APP_BASE, app(6, 0x48000)]];
	const { radio } = await running("dm1701");
	radio.flash.fill(0xFF, 0x4000, 0x6000);	// blank space in the bootloader, which takes the most room
	let s = await enter(radio), sent = ownUsb(s);
	await s.checkLink();
	assert.ok(!sent.includes(OP.READ), "the link check asks for no long reply");
	await keepWriting(s, () => s.writeImage(owned, segs));
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
	s = await reattach(radio, "dm1701");
	await s.configure();
	sent = ownUsb(s);
	// a backup starts with READ, and changes to short replies at the first one cut
	sent.length = 0;
	assert.ok(equal(await s.readFlash(0x08000000, 0x10000), radio.flash.subarray(0, 0x10000)));
	assert.equal(sent.filter((op) => op === OP.READ).length, 1, "one READ");
	sent.length = 0;
	await s.readFlash(0x08000000, 0x1000);
	assert.ok(!sent.includes(OP.READ), "none later");
});

// A slow USB link: replies come in order, 10 ms apart, and one PEEK reply after its 1 s time-out. The asked-again
// request's reply then trails behind, and every later request would take the one before's reply
test("short replies: one late reply is dropped and the read keeps its place", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	const stream = s.s, write = stream.write.bind(stream);
	let peeks = 0, due = 0;
	stream.write = async (f) => {
		const had = stream.buf.length;
		await write(f);
		const reply = stream.buf.slice(had);
		stream.buf = stream.buf.slice(0, had);
		const late = f[1] === OP.PEEK && ++peeks === 3;
		due = Math.max(Date.now() + (late ? 1050 : 2), due + 10);
		setTimeout(() => { stream.buf = new Uint8Array([...stream.buf, ...reply]); }, due - Date.now());
	};
	s.pieces = true;
	const got = await s.readFlash(0x08000000, 0x2000);
	assert.ok(equal(got, radio.flash.subarray(0, 0x2000)));
});

test("short replies: a read with nothing asked again takes no checksum pass", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	const sent = ownUsb(s);
	s.pieces = true;
	assert.ok(equal(await s.readFlash(0x08000000, 0x2000), radio.flash.subarray(0, 0x2000)));
	assert.ok(sent.length && sent.every((op) => op === OP.PEEK), "PEEKs alone, no SUMS");
	// one lost reply: the checksums then check the copy
	const write = s.s.write;
	let peeks = 0;
	s.s.write = async (f) => { await write(f); if (f[1] === OP.PEEK && ++peeks === 3) s.s.clear(); };
	sent.length = 0;
	assert.ok(equal(await s.readFlash(0x08000000, 0x2000), radio.flash.subarray(0, 0x2000)));
	assert.ok(sent.includes(OP.SUMS));
});

test("the link check on the radio's own USB port: replies that never come whole stop the install, with nothing erased", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	ownUsb(s);
	const write = s.s.write, before = radio.flash.slice();
	s.s.write = async (f) => {
		await write(f);
		if (f[1] === OP.PEEK && s.s.buf.length > 400) s.s.buf = s.s.buf.slice(0, 300);
	};
	await assert.rejects(s.checkLink(), (e) => e instanceof CableError && e.code === "unreliable_usb" && /nothing was erased or written/.test(e.message));
	assert.ok(equal(radio.flash, before), "the radio's flash is as it was");
});

test("the link check on the radio's own USB port: a second lost reply stops the install, with nothing erased", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	ownUsb(s);
	const write = s.s.write, before = radio.flash.slice();
	let peeks = 0;
	s.s.write = async (f) => {
		await write(f);
		if (f[1] === OP.PEEK && peeks++ % 2 === 0) s.s.clear();
	};
	await assert.rejects(s.checkLink(), (e) => e instanceof CableError && e.code === "unreliable_usb");
	assert.ok(equal(radio.flash, before), "the radio's flash is as it was");
	assert.ok(peeks < 10, `${peeks} PEEKs`);
});

test("a read of the internal flash in short replies goes on after the radio was silent for a while", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	ownUsb(s);
	const write = s.s.write;
	let peeks = 0;
	s.s.write = async (f) => {
		await write(f);
		if (f[1] === OP.PEEK && ++peeks >= 20 && peeks < 30) s.s.clear();
	};
	assert.ok(equal(await s.readFlash(0x08000000, 0x10000), radio.flash.subarray(0, 0x10000)));
	assert.ok(peeks > 30);
	// and stops at a radio that stays silent
	s.s.write = async (f) => {
		await write(f);
		if (f[1] === OP.PEEK) s.s.clear();
	};
	await assert.rejects(s.readFlash(0x08000000, 0x1000), /no clean read after/);
});

test("a drop past the first erase: the same install carries on through the loader, commit word last", async () => {
	const { radio } = await running("dm1701", { cutAfter: 30 });
	radio.cutOnce = true;
	const owned = fb.f4stub.boards.dm1701.owned;
	const segs = [[APP_BASE, app(6, 0x48000)]];
	const s = await enter(radio);
	const logs = [];
	await keepWriting(s, () => s.writeImage(owned, segs), { log: (m) => logs.push(m) });
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
	assert.ok(logs.some((m) => /carries on/.test(m)), logs.join("\n"));
	radio.powerOn();
	assert.notEqual(radio.mode, "bootloader", "committed: the radio starts its firmware");
});

test("a link that stays down: the radio has no firmware, the loader keeps running, and Try Again finishes", async () => {
	const { radio } = await running("dm1701", { cutAfter: 30 });
	const owned = fb.f4stub.boards.dm1701.owned;
	const segs = [[APP_BASE, app(6, 0x48000)]];
	const s = await enter(radio);
	s.reconnect = async () => { throw new StubError("the loader does not answer on this port"); };
	await assert.rejects(keepWriting(s, () => s.writeImage(owned, segs)), (e) => e instanceof UncommittedError);
	assert.equal(radio.mode, "stub", "the loader still runs");
	radio.cutAfter = null;
	assert.ok(await s.attach(), "Try Again finds the loader");
	await keepWriting(s, () => s.writeImage(owned, segs));
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
});

test("a rerun on a radio whose install stopped part way: touched from the flash, never \"nothing was erased\", and a damaged link check is no cable notice", async () => {
	const { radio } = await running("dm1701", { cutAfter: 30 });
	const owned = fb.f4stub.boards.dm1701.owned;
	const segs = [[APP_BASE, app(6, 0x48000)]];
	const s = await enter(radio);
	s.reconnect = async () => { throw new StubError("gone"); };
	await assert.rejects(keepWriting(s, () => s.writeImage(owned, segs)), (e) => e instanceof UncommittedError);
	radio.cutAfter = null;
	// a new visit takes the loader over: nothing erased in this session, but the commit word reads erased
	const s2 = await reattach(radio, "dm1701");
	await s2.configure();
	assert.equal(await s2.committed(), false);
	radio.probeDamage = 99;
	s2.reconnect = async () => {};
	const err = await keepWriting(s2, () => s2.writeImage(owned, segs)).catch((e) => e);
	assert.ok(err instanceof UncommittedError && !/nothing was erased/.test(err.message), String(err));
	assert.ok(s2.touched);
	radio.probeDamage = 0;
	await keepWriting(s2, () => s2.writeImage(owned, segs));
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
	assert.equal(await s2.committed(), true);
});

test("a left-running loader: taken over for its own radio, refused for another, before anything is sent", async () => {
	const { radio } = await running("dm1701");
	await enter(radio);				// a loader configured for the DM-1701 stays running
	const other = new F4Stub(radio.serialStream(), { log: quiet, board: boards.md380 });
	await assert.rejects(other.takeLeftRunning(), /serves another radio, not the/);
	assert.equal(other.touched, false);
	const same = new F4Stub(radio.serialStream(), { log: quiet, board: boards.dm1701 });
	await same.takeLeftRunning();
	assert.equal(same.touched, false, "taken over, the flash is judged from the radio, not assumed");
	// a healthy radio (committed) whose loader was left running: a damaged link check is the cable notice, firmware intact
	await same.configure();
	radio.probeDamage = 1;
	await assert.rejects(keepWriting(same, () => same.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(6, 0x48000)]])),
		(e) => e instanceof CableError && e.code === "unreliable");
	assert.ok(!radio.events.some((e) => e.startsWith("erase")));
});

// The reload case as the install page walks it (app.js checkRFoundry, leftLoaderNow, the Install button): a page reloaded or a
// new tab after a stop finds RadioFoundry silent, takes the loader over, reads the codec through it and finishes the
// install with the plain build, the codec kept
test("a reload after a stop: RadioFoundry silent, the loader taken over, the codec read through it, the plain build finishes", async () => {
	const { sim, radio } = await running("dm1701", { cutAfter: 30 });
	const board = boards.dm1701;
	const segs = [[APP_BASE, app(6, 0x48000)]];
	const first = await enter(radio);
	first.reconnect = async () => { throw new StubError("the page was closed"); };
	await assert.rejects(keepWriting(first, () => first.writeImage(board.owned, segs)), (e) => e instanceof UncommittedError);
	radio.cutAfter = null;
	const codecBefore = sim.codecSegments.map(([a, d]) => crc32(at(radio, a, d.length)));
	// the new page: the debug link gets no answer, the loader's HELLO does
	const stream = radio.serialStream();
	assert.equal(await probe(new Link(stream, { timeout: 300 })), null);
	const stub = await F4Stub.leftRunning(stream, { log: quiet, board });
	assert.ok(stub, "the loader left running is found");
	assert.equal(await describedCodec(stub, sim.board, sim.fb), sim.board.codec.id, "the codec from its descriptor, read through the loader");
	assert.ok(await readCodec(stub, sim.board, sim.fb), "and the codec windows check out through the loader");
	assert.equal(await stub.committed(), false, "the stop left no commit word");
	await assert.rejects(stub.restartFirmware(), (e) => e.refusal, "no restart without firmware");
	// Continue, then Install: the loader taken over again, the plain build (no codec segments)
	const again = await F4Stub.leftRunning(stream, { log: quiet, board });
	await again.configure();
	await keepWriting(again, () => again.writeImage(board.owned, segs));
	assert.ok(equal(at(radio, APP_BASE, 0x48000), segs[0][1]));
	assert.deepEqual(sim.codecSegments.map(([a, d]) => crc32(at(radio, a, d.length))), codecBefore, "the codec kept");
	await again.restartFirmware();
	const p = await probe(new Link(radio.serialStream()));
	assert.equal(p?.codec, sim.board.codec.id, "RadioFoundry runs again and reports its codec");
});

test("VERSION: an off= too long for the reply is asked for with the build's keys alone", async () => {
	const FULL = "board=dm1701\npreset=custom\n", BUILD = "start=es\npreset=custom\noff=A,B\n";
	const run = async (first, second) => {
		const asked = [];
		const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
			async write(d) {
				const [f] = parseFrames(d), text = f.payload.length ? second : first;
				asked.push([...f.payload]);
				if (text !== null) s.buf = frame(0x82, f.seq, new Uint8Array([0, ...new TextEncoder().encode(text)]));
			}, async close() {} };
		return [await new Link(s, { timeout: 50 }).version(), asked];
	};
	const v = { board: "dm1701", preset: "custom" };
	assert.deepEqual(await run(FULL, BUILD), [{ ...v, start: "es", off: "A,B" }, [[], [1]]]);
	assert.deepEqual(await run(FULL, FULL), [v, [[], [1]]]);	// older firmware: the same reply again
	assert.deepEqual(await run(FULL, null), [v, [[], [1]]]);	// no answer: what the first reply said
	assert.deepEqual(await run(FULL + "off=\n", null), [{ ...v, off: "" }, [[]]]);	// complete: not asked again
	assert.deepEqual(await run("board=dm1701\n", null), [{ board: "dm1701" }, [[]]]);	// from before preset=
});

test("a reload finds no loader where none runs, and refuses one left running for another radio", async () => {
	const { radio } = await running("dm1701");
	assert.equal(await F4Stub.leftRunning(radio.serialStream(), { log: quiet, board: boards.dm1701 }), null, "RadioFoundry itself: no loader");
	radio.leaveLoaderRunning({ committed: true });
	await assert.rejects(F4Stub.leftRunning(radio.serialStream(), { log: quiet, board: boards.md380 }), (e) => e.refusal);
	const stub = await F4Stub.leftRunning(radio.serialStream(), { log: quiet, board: boards.dm1701 });
	assert.equal(await stub.committed(), true, "a loader left with the firmware complete: Restart Radio is offered");
	await stub.restartFirmware();
	assert.equal(radio.mode, "normal");
});

// Install's Detect Radio after a stop (a reload or a new tab): RadioFoundry is silent and the loader answers, as on the
// update's connect step, so the radio its record names is picked and the install goes on through it
test("Detect Radio after a stop: the loader left running names the radio, and the install goes on", async () => {
	const p = await openPage("#sim=dm1701-left");	// practice: the loader a stopped install left running, RadioFoundry silent
	await p.press("Install");
	await p.press("Detect Radio", 300);
	await p.until(/Select Features|did not respond/);
	assert.doesNotMatch(p.text(), /did not respond/);
	assert.match(p.step() || "", /Build/, "on to the build, the radio picked");
});

// Only the install goes on through the loader: the backup needs RadioFoundry's debug link, so its Detect Radio says the
// radio didn't answer rather than moving on to a step that can't read it
test("Detect Radio in the backup task: a loader left running is not taken", async () => {
	const p = await openPage("#sim=dm1701-left");
	await p.press("Back Up");
	await p.press("Detect Radio", 300);
	await p.until(/did not respond|Select Your Radio/);
	assert.match(p.text(), /did not respond/);
	assert.doesNotMatch(p.step() || "", /Back Up/, "still on the radio step");
});

// The update task's connect step doesn't know the radio before it answers: a loader left running is taken without a board,
// and the board id in its record names the radio (app.js leftRadio); an unconfigured loader names none
test("a reload during an update: a loader left running is taken without a board and its record names the radio", async () => {
	const { sim, radio } = await running("dm1701");
	radio.leaveLoaderRunning();
	const stream = radio.serialStream();
	assert.equal(await probe(new Link(stream, { timeout: 300 })), null);
	const stub = await F4Stub.leftRunning(stream, { log: quiet, board: null });
	assert.ok(stub);
	assert.equal(stub.info.boardId, boards.dm1701.stub_id, "the record names the DM-1701's board");
	assert.deepEqual(Object.keys(fb.f4stub.boards).filter((b) => fb.f4stub.boards[b].stub_id === stub.info.boardId), ["dm1701"], "one board per id");
	assert.equal(await describedCodec(stub, sim.board, sim.fb), sim.board.codec.id);
	assert.equal(await stub.committed(), false);
	// the install then goes as on the install task: the loader taken over again with the board
	const again = await F4Stub.leftRunning(stream, { log: quiet, board: boards.dm1701 });
	await again.configure();
	const segs = [[APP_BASE, app(9, 0x40000)]];
	await keepWriting(again, () => again.writeImage(boards.dm1701.owned, segs));
	assert.equal(await again.committed(), true);
	// a loader with no record (unconfigured): no radio to name
	const { radio: bare } = await running("dm1701");
	bare.leaveLoaderRunning();
	bare.stubRecord = null;
	const none = await F4Stub.leftRunning(bare.serialStream(), { log: quiet, board: null });
	assert.equal(none.info.boardId, 0);
});

test("update page: a silent radio is looked for as a loader left running, with the install's notice and no backup", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const conn = src.slice(src.indexOf("async function connectForUpdate("), src.indexOf("async function buildRecord("));
	assert.match(conn, /if \(!p && !S\.fakeC7\) left = await leftLoader\(link, null\);/);
	assert.match(conn, /if \(!p && !left && !cableLeft\) throw await noAnswer\(link\);/, "nor one on a programming cable");
	assert.match(conn, /found = cableLeft \|\| \(left \? await leftCard\(left\) : null\)/);
	// one judgment of the radio a loader names, shared with Detect Radio
	const card = src.slice(src.indexOf("async function leftCard("), src.indexOf("async function leftLoaderNow("));
	assert.match(card, /throw new Error\(t\("flash\.f4\.left_unknown"\)\)/);
	assert.match(card, /if \(!backendOf\(found\.card\)\.loaderInstall\) \{[\s\S]*?if \(!\(await left\.committed\(found\.card\.flash\.bl2\)\)\) throw [^\n]*left_update_mode[^\n]*\n\s*await left\.restartFirmware\(\);/,
		"a radio this page installs on through its update mode: never restarted without firmware");
	assert.equal((src.match(/await leftCard\(left\)/g) || []).length, 2, "the update's connect step and Detect Radio");
	assert.match(conn, /S\.now = await leftLoaderNow\(left\);\s*await codecFromRadio\(left, S\.now\.probe, status\);/, "the codec read through the loader, as on the install task");
	const upd = src.slice(src.indexOf("function updateView()"), src.indexOf("function radioView()"));
	assert.match(upd, /S\.now\.left \? leftNotice\(status,/, "the same notice as the install task");
	assert.match(upd, /S\.updateBackup && !S\.now\.left/, "no backup over a debug link that is silent");
	assert.equal((src.match(/F4Stub\.leftRunning\(/g) || []).length, 1, "one detection, leftLoader");
	assert.equal((src.match(/t\("flash\.f4\.left_title"\)/g) || []).length, 1, "one notice, leftNotice");
});

// app.js needs the DOM: its reload path is checked in its source
test("install page: a silent RadioFoundry step looks for a loader left running and installs through it", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const check = src.slice(src.indexOf("async function checkRFoundry()"), src.indexOf("draw();\n\treturn out;", src.indexOf("async function checkRFoundry()")));
	assert.match(check, /const left = p \|\| !f4Board\(\) \? null : await leftLoader\(link\);\s*if \(!p && !left\) throw await noAnswer\(link\);/, "the HELLO only after a silent probe");
	assert.match(check, /S\.now = await leftLoaderNow\(left\);\s*await codecFromRadio\(left, S\.now\.probe, status\)/, "the codec read through the loader");
	assert.match(src, /async function leftLoaderNow\(stub\) \{\s*const codec = \(await describedCodec\(stub,/);
	assert.match(src, /const loaderOffer = \(\) => \(!f4Board\(\) \? null : S\.now\?\.kind === "rfoundry" && !S\.now\.left/, "a loader left running is no hand-over for a backup");
	const go = src.slice(src.indexOf('const go = button(t("flash.f4.go")'), src.indexOf("await install();", src.indexOf('const go = button(t("flash.f4.go")')));
	assert.match(go, /if \(S\.now\.left\) \{\s*await stub\.takeLeftRunning\(\);[\s\S]{0,300}?\} else await stub\.enterFromRFoundry/, "no hand-over to a loader already running");
	assert.match(go, /stub\.touched = !S\.now\.left\.committed;/, "a stopped install is known before the first request of this one can fail");
	const detail = src.slice(src.indexOf("function leftNotice("), src.indexOf("const grantedRFoundryPorts"));
	assert.match(detail, /!L\.committed \? null : button\(t\("flash\.c7\.connect\.restart"\)/, "Restart Radio only with the firmware complete");
	assert.match(detail, /await stub\.restartFirmware\(\)/, "the one way out of the loader");
	assert.match(src, /-left\)\?\(-bstock\)\?\)\?\(\?:&\|\$\)/, "#sim=<board>-left simulates the reload case");
});

test("a refusal passes through keepWriting as itself, once, even on a radio whose install stopped", async () => {
	const { radio } = await running("dm1701");
	radio.flash.fill(0xFF, APP_BASE - 0x08000000, APP_BASE - 0x08000000 + 4);	// the commit word erased
	const s = await enter(radio);
	let runs = 0;
	const e = await keepWriting(s, () => { runs++; return s.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, new Uint8Array(0x1000)]]); }).catch((x) => x);
	assert.ok(e.refusal && /stack pointer/.test(e.message) && !(e instanceof UncommittedError), String(e));
	assert.equal(runs, 1);
	// and the restart out of the loader reads the commit word first: erased, so refused with nothing sent
	await assert.rejects(s.restartFirmware(), (x) => x.refusal);
	assert.equal(radio.mode, "stub");
});

test("a new visit to a radio whose install stopped with a shared sector erased: refused without its saved copy, put back with it", async () => {
	const owned = [[APP_BASE, 0x08050C44]];
	const segs = [[APP_BASE, app(4, 0x44000)]];
	const { radio } = await running("md380");
	const sec6 = at(radio, 0x08040000, 0x20000).slice();
	// what a stop right after sector 6's erase leaves: the commit word and sector 6 erased
	radio.flash.fill(0xFF, APP_BASE - 0x08000000, APP_BASE - 0x08000000 + 4);
	radio.flash.fill(0xFF, 0x40000, 0x60000);
	const s = await enter(radio);
	const err = await keepWriting(s, () => s.writeImage(owned, segs)).catch((e) => e);
	assert.ok(err.refusal && err.keptNeeded?.index === 6, String(err));
	assert.ok(!radio.events.some((e) => e.startsWith("erase")), "nothing erased: 0xFF never written over the codec bytes");
	// another sector's copy (or a copy that doesn't fit the read-back) is refused as well
	await assert.rejects(s.writeImage(owned, segs, { keptFrom: new Map([[6, new Uint8Array(0x1000)]]) }), (e) => !!e.keptNeeded);
	await keepWriting(s, () => s.writeImage(owned, segs, { keptFrom: new Map([[6, sec6]]) }));
	assert.ok(equal(at(radio, 0x08050C44, 0x08060000 - 0x08050C44), sec6.subarray(0x10C44)), "the bytes that are not the firmware's are back");
	assert.ok(equal(at(radio, APP_BASE, 0x44000), segs[0][1]));
	assert.equal(await s.committed(), true);
});

test("the link check reads the bootloader (full blocks even with the application erased) and counts the bytes on the cable", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	radio.flash.fill(0xFF, APP_BASE - 0x08000000, APP_BASE - 0x08000000 + 0x40000);
	const moved = await s.linkBlocks(8);
	assert.ok(moved >= 8 * 4096, `${moved} bytes`);
});

test("a drop after a shared sector's erase: the first plan's copy is kept, handed out once, and the other bytes come back", async () => {
	const owned = [[APP_BASE, 0x08050C44]];
	const segs = [[APP_BASE, app(4, 0x44000)]];
	// the programs sent before sector 6's erase, from a run without a cut: the cable goes right after that erase
	const probe = (await running("md380")).radio;
	let at6 = null;
	const push = probe.events.push.bind(probe.events);
	probe.events.push = (e) => { if (e === "erase 6") at6 = probe.programs; return push(e); };
	await (await enter(probe)).writeImage(owned, segs);
	assert.ok(at6 !== null);
	const { radio } = await running("md380", { cutAfter: at6 });
	radio.cutOnce = true;
	const sec6 = at(radio, 0x08040000, 0x20000).slice();
	const s = await enter(radio);
	const kept = [];
	await keepWriting(s, () => s.writeImage(owned, segs, { onKept: async (sec) => kept.push(sec) }));
	assert.equal(kept.length, 1, "one copy, from the first plan");
	assert.ok(equal(kept[0].kept, sec6));
	assert.ok(equal(at(radio, 0x08050C44, 0x08060000 - 0x08050C44), sec6.subarray(0x10C44)), "the rest of sector 6 is as it was");
	assert.ok(equal(at(radio, APP_BASE, 0x44000), segs[0][1]));
});

// app.js needs the DOM, so its install failure path is checked in its source
test("install page: Try Again reconnects like the hand-over, and a radio that may have no firmware is never restarted", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const at = src.indexOf("const noFirmware = stub.mayBeIncomplete();");
	assert.ok(at > 0, "the one fact: the commit word as this run read it, or an erase since; no fresh read that may fail");
	const install = src.slice(src.indexOf("const install = async () => {"), src.indexOf("const repick = () =>"));
	assert.doesNotMatch(install, /readState/, "the write path reads the state once (writeImage)");
	const verified = install.slice(install.indexOf("log.add(S.stubResult);"), install.indexOf("} catch (e) {"));
	assert.doesNotMatch(verified, /restartFirmware/, "a restart read that fails is no failed install");
	assert.match(install, /if \(!stub\.resetSent\) \{[\s\S]{0,200}?S\.stubResult = t\("flash\.stub\.verified_no_restart"\)/);
	assert.doesNotMatch(src, /serves another radio/, "a wrong radio is told by the refusal, not by its English text");
	assert.match(src.slice(at, at + 1600), /if \(e\.codecGuard && !noFirmware\)/, "the codec guard's restart only with firmware in place");
	assert.match(src.slice(at, at + 1600), /if \(e\.keptNeeded\)[\s\S]*filePicker\(t\("flash\.f4\.kept_pick_button"\)[\s\S]*keptFrom\.set\(index, f\.data\)/, "the saved copy is picked, not guessed");
	const panelSrc = src.slice(src.indexOf("function stubPanel("), src.indexOf("const repick = () =>"));
	assert.match(panelSrc, /if \(!restarted && stub\.mayBeIncomplete\(\)\) return keepOn\(\);/, "a refused restart keeps the radio on");
	assert.doesNotMatch(panelSrc, /stub\.resetChip\(\)/, "every restart from the install panel goes through restartFirmware");
	const readers = readFileSync(new URL("../static/js/flasher/readers.js", import.meta.url), "utf8");
	assert.doesNotMatch(readers, /\.resetChip\(\)/, "the backup reader leaves the loader through restartFirmware too");
	const again = src.slice(src.indexOf('button(t("flash.f4.again")', at), src.indexOf("{ primary: true }", at));
	assert.match(again, /await stub\.reconnect\(\)/, "the loader's port again, or the one that came back");
	assert.match(again, /return repick\(\)/, "a port the page can't open without asking: one click picks it");
	assert.doesNotMatch(again, /stub\.attach\(\)/);
});

test("SPI flash: only changed sectors are written, then verified; outside the chip is refused", async () => {
	const { radio } = await running();
	const s = await enter(radio);
	const data = radio.spi.slice(0, 0x20000);
	data.set(randomBytes(rng(9), 0x1800), 0x5000);
	assert.deepEqual(await s.spiWrite(data, 0), { written: 2, same: 30 });
	assert.ok(equal(radio.spi.subarray(0, 0x20000), data));
	assert.deepEqual(await s.diff(data, 0, MEM_SPI), []);
	const back = await s.readFlash(0x4000, 0x4000, { mem: MEM_SPI });
	assert.ok(equal(back, data.subarray(0x4000, 0x8000)));
	await assert.rejects(s.spiWrite(new Uint8Array(0x2000), 0x1FF000), StubError);
});

// A backup through the loader the way the backup step runs it
async function backupVia(radio, sim, what, { patch = () => {}, spiSize = radio.spi.length } = {}) {
	const link = new Link(radio.serialStream());
	patch(link);
	let handedOver = false;
	const loader = f4LoaderReader(link, { stubJson: async () => stubJson, reopen: async () => radio.serialStream(), board: fb.f4stub.boards[radio.board.id], onHandOver: () => { handedOver = true; } });
	const parts = await readRadio(link, sim.board, { backup: { spi_size: spiSize } }, { what, readers: [loader] });
	return { parts, loader, handedOver, get: (w) => parts.find((x) => x.what === w) };
}

test("backup through the loader, every loader board: the security registers over the debug link, both memories through the loader, then RadioFoundry again", async () => {
	for (const [id, adopt] of f4Boards.flatMap((id) => [[id, true], [id, false]])) {
		const { sim, radio } = await running(id, { adopt });
		const b = await backupVia(radio, sim, {});
		assert.ok(b.loader.used && b.handedOver);
		assert.deepEqual(radio.events, ["stub (from RadioFoundry)", "reset"]);
		assert.equal(radio.mode, "normal", "the radio runs RadioFoundry again");
		assert.ok(b.get("security-registers").complete, "read before the hand-over, and again through the loader");
		assert.deepEqual(b.get("security-registers").data, radio.security);
		assert.equal(b.parts.filter((x) => x.what === "security-registers").length, 1, "the two reads agree: one copy");
		const internal = b.get("internal-flash");
		assert.equal(internal.addr, APP_BASE);
		assert.ok(internal.complete);
		assert.deepEqual(internal.data, radio.flash.subarray(APP_BASE - 0x08000000));
		const spi = b.get("spi-flash");
		assert.ok(spi.complete);
		assert.deepEqual(spi.data, radio.spi);
	}
});

test("security registers: a build without them in the codeplug protocol gets them through the loader's SREAD", async () => {
	for (const id of f4Boards) {
		const { sim, radio } = await running(id, { cpsSecurity: false });
		const b = await backupVia(radio, sim, { internal: false, spi: "none" });
		assert.ok(b.loader.used, "the loader opened for the calibration alone");
		assert.deepEqual(b.get("security-registers").data, radio.security);
		assert.equal(radio.mode, "normal", "and RadioFoundry runs again");
	}
});

test("security registers: the codeplug protocol's copy alone without SREAD (a protocol 4 stub), both when the reads differ", async () => {
	const { sim, radio } = await running("dm1701", { stubVersion: 4 });
	const old = await backupVia(radio, sim, {});
	assert.deepEqual(old.get("security-registers").data, radio.security);
	const { sim: sim2, radio: radio2 } = await running("dm1701");
	const differ = await backupVia(radio2, sim2, {}, { patch: (link) => {
		const read = link.cpsRead.bind(link);
		link.cpsRead = async (area, addr, len) => { const d = await read(area, addr, len); if (area === 10 && d) d[0] ^= 1; return d; };
	} });
	assert.deepEqual(differ.get("security-registers").data, radio2.security, "the loader's CRC-checked copy is the one kept");
	const other = differ.parts.find((x) => x.file === "security-registers-codeplug-protocol.bin");
	assert.ok(other && !other.complete && other.data[0] === (radio2.security[0] ^ 1));
});

test("backup without stub entry: the loader doesn't start and the debug link reads everything, RadioFoundry untouched", async () => {
	const { sim, radio } = await running("dm1701", { stubEntry: false });
	const b = await backupVia(radio, sim, { spi: "none" });
	assert.ok(!b.loader.used && !b.handedOver);
	assert.deepEqual(radio.events, []);
	assert.deepEqual(b.get("internal-flash").data, radio.flash.subarray(APP_BASE - 0x08000000));
	assert.equal(b.get("spi-flash"), undefined);
});

test("a chip whose flash size register reads short: the internal flash over the debug link, in full, the SPI flash through the loader", async () => {
	const { sim, radio } = await running("dm1701", { flashKb: 512 });
	radio.flash.set(randomBytes(rng(4), 0x4000), 0x0F0000);	// the top sectors, past the register's 512 KB
	const b = await backupVia(radio, sim, {});
	assert.ok(b.loader.used, "the loader still reads the SPI flash");
	assert.equal(radio.mode, "normal");
	const internal = b.get("internal-flash");
	assert.ok(internal.complete);
	assert.deepEqual(internal.data, radio.flash.subarray(APP_BASE - 0x08000000), "up to the board's flash end");
	assert.deepEqual(b.get("spi-flash").data, radio.spi);
	// the same chip, internal flash only: no hand-over at all
	const only = await backupVia(radio, sim, { spi: "none" });
	assert.ok(!only.loader.used);
	assert.deepEqual(only.get("internal-flash").data, radio.flash.subarray(APP_BASE - 0x08000000));
});

test("the loader refuses a read past the chip's register size (what the debug link read avoids)", async () => {
	const { radio } = await running("dm1701", { flashKb: 512 });
	const s = await enter(radio);
	assert.equal(s.info.flashKb, 512);
	await assert.rejects(s.readFlash(0x0807C000, 0x10000), /refused: status 0xd/);
});

test("a register that reads short: a backup whose INFO_CHIP goes unanswered still reads the internal flash in place", async () => {
	// OPENDIGITALRADIO-17 on a build with the size check: the loader read the internal flash and refused the top
	const { sim, radio } = await running("dm1701", { flashKb: 512 });
	radio.flash.set(randomBytes(rng(5), 0x4000), 0x0F0000);
	let asked = 0;
	const b = await backupVia(radio, sim, {}, { patch: (link) => { link.chip = async () => { asked++; throw new Error("no answer to command 0xb"); }; } });
	assert.equal(asked, 2, "asked twice");
	const internal = b.get("internal-flash");
	assert.ok(internal.complete);
	assert.deepEqual(internal.data, radio.flash.subarray(APP_BASE - 0x08000000));
	assert.deepEqual(b.get("spi-flash").data, radio.spi, "the loader reads the SPI flash");
	assert.equal(radio.mode, "normal");
});

test("a register that reads short: install refused before anything is erased when the firmware's flash reaches past it", async () => {
	// OPENDIGITALRADIO-34: an MD-UV380 whose register reads 512 KB, its firmware owning sectors past 0x08080000
	for (const id of Object.keys(fb.f4stub.boards)) {
		const owned = fb.f4stub.boards[id].owned;
		const covers = Math.ceil((Math.max(...owned.map(([, hi]) => hi)) - 0x08000000) / 1024);	// a register as large as the firmware's flash
		assert.equal(registerShort(covers, owned), false, id);
		assert.equal(registerShort(null, owned), false, `${id}: unknown is not short`);
		const short = registerShort(512, owned);
		assert.equal(short, owned.some(([, hi]) => hi > 0x08080000), id);
		if ((fb.f4stub.boards[id].target || "stm32f4") !== "stm32f4") continue;	// the simulated radio is a DFU one
		const { radio } = await running(id, { flashKb: 512 });
		const s = await enter(radio);
		const before = radio.events.length;
		const write = s.writeImage(owned, [[APP_BASE, app(6, 0x20000)]]);
		if (short) {
			await assert.rejects(write, /reads 512 KB.*update mode/);
			assert.ok(!radio.events.slice(before).some((e) => /^erase/.test(e)), `${id}: nothing erased`);
		} else {
			await write;	// the firmware's flash fits under the register: the loader writes it
			assert.ok(equal(at(radio, APP_BASE, 0x20000), app(6, 0x20000)), id);
		}
	}
	assert.ok(Object.values(fb.f4stub.boards).some((b) => registerShort(512, b.owned)), "a board that needs the bootloader then");
	const { radio } = await running("dm1701", { flashKb: 2048 });
	await assert.rejects((await enter(radio)).writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(6, 0x1000)]]), /2048 KB/);
});

test("hand-over on a port that went away: says so, not \"built without CONFIG_STUB_ENTRY\"", async () => {
	const dead = { buf: new Uint8Array(0), clear() {}, take: () => new Uint8Array(0), write: async () => {} };
	const s = new F4Stub(dead, { log: quiet });
	await assert.rejects(s.enterFromRFoundry(image, () => {}, { entry: stubJson.run }), (e) => {
		assert.ok(e instanceof StubError);
		assert.match(e.message, /does not answer/);
		assert.doesNotMatch(e.message, /CONFIG_STUB_ENTRY/);
		return true;
	});
	assert.equal(await Stub.rfoundryOffer(new Link(dead, { timeout: 50 })), null, "not strict: null as before");
});

test("a codeplug-only backup with no reader reads over the debug link", async () => {
	const { sim, radio } = await running("dm1701");
	const parts = await readRadio(new Link(radio.serialStream()), sim.board, { backup: { spi_size: radio.spi.length } }, { what: { internal: false, spi: "codeplug" } });
	assert.deepEqual(radio.events, []);
	assert.equal(parts.find((x) => x.what === "spi-flash").data.length, 0x120000);
});

// Some radios of a model came with a smaller memory chip than the board's (1 MB where radios.json says 16 MB): RadioFoundry
// then has no flash map for it. A read past the chip's end is refused, so the backup reads the chip the radio has
test("a backup of a radio with a smaller memory chip reads that chip, through the loader and over the debug link", async () => {
	const BOARD_SPI = 0x1000000;
	// the loader's own probe (HELLO) gives the size, with no radio info to say it
	let { sim, radio } = await running("dm1701", { spiSize: 0x100000, noMap: true, radioInfo: false });
	radio.spi.set(randomBytes(rng(4), 0x1000), 0xFF000);
	const b = await backupVia(radio, sim, {}, { spiSize: BOARD_SPI });
	assert.ok(b.loader.used);
	assert.ok(b.get("spi-flash").complete);
	assert.deepEqual(b.get("spi-flash").data, radio.spi);
	// over the debug link: the radio info gives it
	({ sim, radio } = await running("dm1701", { spiSize: 0x100000, noMap: true }));
	for (const spi of ["full", "codeplug"]) {
		const parts = await readRadio(new Link(radio.serialStream()), sim.board, { backup: { spi_size: BOARD_SPI } }, { what: { internal: false, spi } });
		const got = parts.find((x) => x.what === "spi-flash");
		assert.deepEqual(got.data, radio.spi, spi);
		assert.equal(got.complete, spi === "full");
		assert.ok(parts.some((x) => x.what === "radio-info"));
	}
	assert.equal((await new Link(radio.serialStream()).storageInfo()).region, "nomap", "no settings region on that chip");
});

test("a read that fails inside the loader restarts the radio before the error goes up", async () => {
	const { sim, radio } = await running("dm1701");
	const link = new Link(radio.serialStream());
	const loader = f4LoaderReader(link, { stubJson: async () => stubJson, reopen: async () => radio.serialStream(), board: fb.f4stub.boards.dm1701 });
	const read = loader.read;
	loader.read = async (mem, ...rest) => { if (mem === "spi") throw new StubError("cable trouble"); return read(mem, ...rest); };
	await assert.rejects(readRadio(link, sim.board, { backup: { spi_size: radio.spi.length } }, { readers: [loader] }), /cable trouble/);
	assert.deepEqual(radio.events, ["stub (from RadioFoundry)", "reset"]);
	assert.equal(radio.mode, "normal");
});


// Issue 1625: Stop reaches a read that goes through the loader (f4LoaderReader used to drop the signal). The read ends at its
// next block, the radio is restarted into RadioFoundry as after a failure, and the next backup completes
test("a backup stopped inside the loader restarts the radio, and the next backup completes", async () => {
	for (const mem of ["internal", "spi"]) {
		const { sim, radio } = await running("dm1701");
		const link = new Link(radio.serialStream());
		const loader = f4LoaderReader(link, { stubJson: async () => stubJson, reopen: async () => radio.serialStream(), board: fb.f4stub.boards.dm1701 });
		const ctl = new AbortController();
		const read = loader.read;
		// Stop pressed after the first block of the memory under test came in
		loader.read = (m, addr, n, opts = {}) => read(m, addr, n, { ...opts, progress: (d, total) => { opts.progress?.(d, total); if (m === mem) ctl.abort(); } });
		const spec = { backup: { spi_size: radio.spi.length } };
		await assert.rejects(readRadio(link, sim.board, spec, { readers: [loader], signal: ctl.signal }), /stopped/, mem);
		assert.deepEqual(radio.events, ["stub (from RadioFoundry)", "reset"], `${mem}: the loader was left and the radio restarted`);
		assert.equal(radio.mode, "normal", `${mem}: the radio runs RadioFoundry again`);
		const again = await backupVia(radio, sim, {});
		assert.ok(again.get("spi-flash").complete, `${mem}: a second backup completes`);
		assert.deepEqual(again.get("spi-flash").data, radio.spi);
	}
});

// A backup stopped inside the loader on a radio that does not answer again: the notice must not say the backup is saved or
// the radio is ready. One stopped variant replaces both notices (the page's own text, as the checks above do)
test("a stopped backup on a radio that stays silent shows one notice that says nothing was saved and the radio has not restarted", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const at = src.indexOf("if (isStopped(e)) {");
	const stopped = src.slice(at, src.indexOf("} else {", at));
	assert.match(stopped, /status\.replaceChildren\(back \? notice\(t\("flash\.backup\.stopped"\), "info"\) :\s*notice\(t\(noScreen\(\) \? "flash\.backup\.stopped_not_back_noscreen" : "flash\.backup\.stopped_not_back"\), "action"\)\);/);
	assert.doesNotMatch(stopped, /flash\.backup\.not_back/, "the saved-backup notice is not shown for a stopped backup");
	for (const lang of ["en", "es", "it", "zh"]) {
		const cat = JSON.parse(readFileSync(new URL(`../i18n/${lang}.json`, import.meta.url), "utf8"));
		for (const key of ["flash.backup.stopped_not_back", "flash.backup.stopped_not_back_noscreen"]) assert.ok(cat[key], `${lang}: ${key}`);
	}
	assert.match(JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"))["flash.backup.stopped_not_back"], /^The backup was stopped, and nothing was saved\. The radio has not restarted yet\./);
});

test("a backup stopped over the debug link ends the codeplug session, and the next backup completes", async () => {
	const { sim, radio } = await running("dm1701");
	const link = new Link(radio.serialStream());
	let closed = 0;
	const cpsClose = link.cpsClose.bind(link);
	link.cpsClose = () => { closed++; return cpsClose(); };
	const ctl = new AbortController();
	const spec = { backup: { spi_size: radio.spi.length } };
	const progress = (what, d) => { if (what === "spi" && d > 0) ctl.abort(); };
	await assert.rejects(readRadio(link, sim.board, spec, { what: { internal: false, spi: "full", security: false }, signal: ctl.signal, progress }), /stopped/);
	assert.equal(closed, 1, "the codeplug session was ended, not left open");
	const parts = await readRadio(new Link(radio.serialStream()), sim.board, spec, { what: { internal: false, spi: "full", security: false } });
	assert.deepEqual(parts.find((x) => x.what === "spi-flash").data, radio.spi);
});

// ---- protocol 4: the board record

// A stream that answers each request op with a fixed reply frame (stub/f4stub.py's FakeF4 bytes)
function replay(answers, sent = []) {
	const s = {
		buf: new Uint8Array(0),
		clear() { s.buf = new Uint8Array(0); },
		take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
		async write(frame) {
			sent.push(frame);
			const a = answers[frame[1]].shift();
			const body = fromHex(a.body);
			const sum = body.reduce((x, y) => (x + y) & 0xFF, 0);
			s.buf = new Uint8Array([0x02, a.status, body.length >> 8, body.length & 0xFF, sum, 0x03, ...body]);
		},
	};
	return s;
}

test("board records: the page sends stub/f4stub.py's bytes for every radio", () => {
	assert.equal(fb.f4stub.protocol, vectors.protocol);
	assert.equal(stubJson.protocol, vectors.protocol, "the embedded stub speaks the protocol the records are for");
	for (const [k, t] of Object.entries(vectors.targets)) {
		assert.ok(TARGETS[k] && TARGETS[k].hello === t.hello, `the page knows the ${k} stub`);
		assert.equal(stubJson.targets[k].protocol, t.protocol, `the ${k} image speaks its protocol`);
	}
	assert.deepEqual(Object.keys(fb.f4stub.boards).sort(), Object.keys(vectors.records).sort());
	for (const [bid, rec] of Object.entries(vectors.records)) {
		const b = fb.f4stub.boards[bid];
		assert.equal(b.record, rec, bid);
		// layout 2 (a GD32F30x or AT32F43x board with an SPI NAND) carries 8 more bytes
		assert.equal(fromHex(rec).length, vectors.targets[b.target].rec_len + (fromHex(rec)[1] === 2 ? 8 : 0), `${bid}: the ${b.target} record length`);
		assert.equal(fromHex(rec)[0], b.stub_id);
	}
	assert.ok(fb.f4stub.boards.dm1701.v2_wiring && fb.f4stub.boards.md380.v2_wiring && !vectors.test_board.v2_wiring);
});

test("CONFIG against stub/f4stub.py's simulated stub: the record goes out byte for byte and the echo is accepted", async () => {
	for (const [bid, h] of Object.entries(vectors.hello)) {
		const sent = [];
		const b = fb.f4stub.boards[bid];
		const s = new F4Stub(replay({ [OP.HELLO]: [h.before, h.after], [OP.CONFIG]: [h.config] }, sent), { log: quiet, board: b });
		const before = await s.hello();
		assert.equal(before.version, vectors.targets[b.target].protocol);
		assert.equal(before.appBase, 0, "no application base before a record");
		assert.equal(before.spiSize, 0);
		assert.ok(!s.configured);
		await s.configure();
		assert.ok(s.configured, bid);
		assert.equal(sent[1][1], OP.CONFIG);
		assert.equal(toHex(sent[1].subarray(6)), vectors.records[bid], `${bid}: CONFIG payload`);
		assert.equal(s.info.appBase, b.app_base);
		assert.equal(s.info.boardId, b.stub_id);
	}
});

test("the fake radio's stub answers HELLO as stub/f4stub.py's does, before and after CONFIG", async () => {
	for (const [bid, h] of Object.entries(vectors.hello).filter(([bid]) => f4Boards.includes(bid))) {
		const { radio } = await running(bid);
		radio.spi = new Uint8Array(0x10000).fill(0xFF);	// FakeF4's SPI flash size
		radio.mode = "stub";
		const out = [];
		const ask = (op, p = new Uint8Array(0)) => { out.length = 0; radio.stubOp(op, p, (st, body = new Uint8Array(0)) => out.push({ status: st, body: toHex(body) })); return out[0]; };
		assert.deepEqual(ask(OP.HELLO), h.before, `${bid} before`);
		assert.deepEqual(ask(OP.CONFIG, fromHex(vectors.records[bid])), h.config);
		assert.deepEqual(ask(OP.HELLO), h.after, `${bid} after`);
	}
});

test("writes before CONFIG: the page refuses them, and the stub answers 0x11 to a page that sends one anyway", async () => {
	const { radio } = await running();
	const s = await enter(radio, { configure: false });
	assert.ok(!s.configured);
	assert.equal(s.info.appBase, 0);
	await assert.rejects(s.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(2, 0x1000)]]), /not configured/);
	await assert.rejects(s.spiWrite(new Uint8Array(0x1000), 0), /not configured/);
	// bypass the page's own check: the stub's status 0x11
	await assert.rejects(s.request(OP.ERASE, new Uint8Array([3, 0x46, 0x34, 0x53, 0x42]), { retries: 0 }), (e) => e.status === 0x11 && /no board configuration/.test(e.message));
	assert.ok(!radio.events.some((e) => e.startsWith("erase")));
	assert.ok(at(radio, APP_BASE, 4).some((b) => b !== 0xFF), "RadioFoundry untouched");
	// reads of the internal flash work unconfigured
	assert.equal((await s.readFlash(APP_BASE, 0x1000)).length, 0x1000);
});

test("a refused record and an echo that differs both stop before anything is written", async () => {
	for (const [stubConfig, why] of [["refuse", /refused the Baofeng DM-1701's board record/], ["garble", /did not take the Baofeng DM-1701's board record/]]) {
		const { radio } = await running("dm1701", { stubConfig });
		const s = await enter(radio, { configure: false });
		await assert.rejects(s.configure(), why);
		assert.ok(!s.configured);
		await assert.rejects(s.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(2, 0x1000)]]), /not configured/);
		assert.ok(!radio.events.some((e) => e.startsWith("erase")), stubConfig);
		assert.equal(radio.configs, 1);
	}
});

test("a record the stub's checks refuse (application base in sector 0) answers bad argument and leaves it unconfigured", async () => {
	const { radio } = await running();
	const s = await enter(radio);
	const bad = fromHex(vectors.records.dm1701);
	bad.set([0x08, 0x00, 0x00, 0x00], 8);
	await assert.rejects(s.request(OP.CONFIG, bad, { retries: 0 }), (e) => e.status === 0x0D);
	await s.hello();
	assert.ok(!s.configured, "the earlier record no longer holds");
	assert.equal(s.info.appBase, 0);
	await assert.rejects(s.request(OP.ERASE, new Uint8Array([3, 0x46, 0x34, 0x53, 0x42]), { retries: 0 }), (e) => e.status === 0x11);
});

// A second page session on a stub that still runs (the "again" button, or a page reloaded): HELLO only, no hand-over
async function reattach(radio, board) {
	const s = new F4Stub(radio.serialStream(), { log: quiet, board: boards[board] });
	await s.hello();
	return s;
}

test("another radio's record finds no SPI flash, and a stub configured once is not sent CONFIG again", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio, { board: OTHER });	// other wiring on a DM-1701
	assert.ok(s.configured);
	assert.equal(s.info.spiSize, 0);
	assert.throws(() => s.needSpi(), /no SPI flash/);
	const again = await reattach(radio, "dm1701");
	assert.ok(!again.configured, "the echo is the other record");
	await again.configure();
	assert.equal(radio.configs, 2);
	assert.equal(again.info.spiSize, radio.spi.length);
	const third = await reattach(radio, "dm1701");
	assert.ok(third.configured, "the echo already matches");
	await third.configure();
	assert.equal(radio.configs, 2, "no second CONFIG");
});

test("a protocol 2 stub left running serves the DM-1701 but not a board with other wiring", async () => {
	const { radio } = await running("dm1701", { stubVersion: 2 });
	const s = await enter(radio);
	assert.ok(s.configured);
	assert.equal(radio.configs, 0, "no CONFIG to a protocol 2 stub");
	assert.equal(s.info.spiSize, radio.spi.length);
	const s2 = await reattach(radio, OTHER);
	await assert.rejects(s2.configure(), /can't serve the SPI2 test board/);
	assert.ok(!s2.configured);
});

test("backup through the loader on a radio whose stub refuses the record: the radio restarts into RadioFoundry and the error goes up", async () => {
	const { sim, radio } = await running("dm1701", { stubConfig: "refuse" });
	await assert.rejects(backupVia(radio, sim, {}), /refused/);
	assert.deepEqual(radio.events, ["stub (from RadioFoundry)", "reset"]);
	assert.equal(radio.mode, "normal");
});

test("protected regions: an SPI restore keeps the radio's bytes there, erases and installs over one are refused", async () => {
	const { radio } = await running();
	const s = await enter(radio);
	s.board = { ...s.board, protect: [
		{ mem: "data", start: 0x2000, end: 0x4000, what: "test (x.md 1)" },
		{ mem: "progmem", start: 0x20000, end: 0x40000, what: "test (x.md 1)" }] };
	const before = radio.spi.slice(0, 0x8000);
	const data = before.slice();
	data.fill(0x5A, 0x1000, 0x5000);
	assert.deepEqual(await s.spiWrite(data, 0), { written: 2, same: 6 });
	assert.ok(equal(radio.spi.subarray(0x2000, 0x4000), before.subarray(0x2000, 0x4000)), "protected sectors kept");
	assert.ok(equal(radio.spi.subarray(0x1000, 0x2000), data.subarray(0x1000, 0x2000)) && equal(radio.spi.subarray(0x4000, 0x5000), data.subarray(0x4000, 0x5000)));
	await assert.rejects(s.erase(5), /protected region/);
	await assert.rejects(s.program(0x08020000, new Uint8Array(4)), /protected region/);
	const flash = radio.flash.slice();
	await assert.rejects(s.writeImage(fb.f4stub.boards.dm1701.owned, [[APP_BASE, app(2, 0x30000)]]), /protected region/);
	assert.ok(equal(radio.flash, flash), "nothing erased");
});


// ---- the GD32F30x and AT32F43x stubs (docs/spec/stub-gd32f30x.md, stub-at32f43x.md): the
// same driver with each target's name, magic, sectors, program unit and 8 byte record. pfx: their headers' prefix;
// other: another such target; kb: the flash the simulated chip reports
const SHORT = [
	{ key: "gd32f30x", pfx: "GD32", header: "stub/gd32f30x/gd32stub_header.h", defs: "stub/gd32f30x/gd32stub.h", more: ["platform/gd32f30x/fmc.h"], sectors: gd32Sectors, magic: GD32_MAGIC, other: "at32f43x" },
	{ key: "at32f43x", pfx: "AT32", header: "stub/at32f43x/at32stub_header.h", defs: "stub/at32f43x/at32stub.h", sectors: at32Sectors, magic: AT32_MAGIC, other: "gd32f30x" },
];
const boardsOf = (key) => Object.keys(fb.f4stub.boards).filter((id) => fb.f4stub.boards[id].target === key);

// A short-record stub's engine rules (stub/common/stubeng.c): the target's sectors and program unit, CONFIG's 8-byte
// record, nothing written before it, the interlock on the sector at the record's application base. A stream as replay()'s
class ShortSim {
	constructor(flash, t = SHORT[0]) {
		this.flash = flash;
		this.t = t;
		this.rec = null;
		this.erased = [];
		this.buf = new Uint8Array(0);
	}
	clear() { this.buf = new Uint8Array(0); }
	take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; }
	reply(st, body = new Uint8Array(0)) {
		const sum = body.reduce((x, y) => (x + y) & 0xFF, 0);
		this.buf = new Uint8Array([...this.buf, 0x02, st, body.length >> 8, body.length & 0xFF, sum, 0x03, ...body]);
	}
	base() { return this.rec ? ((this.rec[4] << 24) | (this.rec[5] << 16) | (this.rec[6] << 8) | this.rec[7]) >>> 0 : 0; }
	word(a) { const o = a - 0x08000000; return (this.flash[o] | (this.flash[o + 1] << 8) | (this.flash[o + 2] << 16) | (this.flash[o + 3] << 24)) >>> 0; }
	async write(f) {
		const op = f[1], p = f.subarray(6, 6 + ((f[2] << 8) | f[3]));
		const u32 = (o) => ((p[o] << 24) | (p[o + 1] << 16) | (p[o + 2] << 8) | p[o + 3]) >>> 0;
		const be = (n, k) => Array.from({ length: k }, (_, i) => (n >>> (8 * (k - 1 - i))) & 0xFF);
		const kb = this.t.kb || 1024, unit = TARGETS[this.t.key].unit, base = this.base(), secs = this.t.sectors(kb);
		const commit = secs.find((s) => s.addr === base);
		if ([OP.ERASE, OP.PROGRAM].includes(op) && !this.rec) return this.reply(0x11);
		if (op === OP.HELLO) {
			const rec = this.rec || new Uint8Array(0);
			return this.reply(OK, new Uint8Array([...new TextEncoder().encode(TARGETS[this.t.key].hello), 1, ...be(4104, 2), ...be(kb, 2), 0xAA,
				1 | (this.rec ? 0x80 : 0), ...be(base, 4), 0, 0, 0, 0, 0, 0, 0, this.rec ? rec[0] : 0, rec.length, ...rec]));
		}
		if (op === OP.CONFIG) {
			// layout 1, or 2: layout 1 and an SPI NAND (8 more bytes), as stub/f4stub.py's simulated stub takes them
			const ok = (p.length === 8 && p[1] === 1 || p.length === 16 && p[1] === 2) && p[0] && !p[2] && !p[3];
			this.rec = ok ? p.slice() : null;
			return this.reply(ok ? OK : 0x0D);
		}
		if (op === OP.PEEK) {
			const o = u32(0) - 0x08000000;
			return this.reply(OK, this.flash.slice(o, o + ((p[4] << 8) | p[5])));
		}
		if (op === OP.SUMS) {
			const a = u32(0), k = (p[4] << 8) | p[5], out = [];
			for (let i = 0; i < k; i++) {
				const o = a - 0x08000000 + i * 4096, blk = this.flash.subarray(o, o + 4096);
				out.push(...be(crc32(blk), 4), blk.every((x) => x === 0xFF) ? 1 : 0);
			}
			return this.reply(OK, new Uint8Array(out));
		}
		if (op === OP.READ) {
			// one record per 4 KB block: CRC-32, method (0 raw, 2 blank), length, then the bytes unless blank
			const a = u32(0);
			for (let i = 0; i < p[4]; i++) {
				const o = a - 0x08000000 + i * 4096, blk = this.flash.subarray(o, o + 4096), blank = blk.every((x) => x === 0xFF);
				this.reply(OK, new Uint8Array([...be(crc32(blk), 4), blank ? 2 : 0, ...be(blank ? 0 : 4096, 2), ...(blank ? [] : blk)]));
			}
			return;
		}
		if (op === OP.ERASE) {
			const s = secs[p[0]];
			if (u32(1) !== this.t.magic || !s || p[0] < commit.index || (p[0] !== commit.index && this.word(base) !== 0xFFFFFFFF)) return this.reply(0x0F);
			this.flash.fill(0xFF, s.addr - 0x08000000, s.addr - 0x08000000 + s.size);
			this.erased.push(p[0]);
			return this.reply(OK);
		}
		if (op === OP.PROGRAM) {
			const a = u32(0), d = p.subarray(4), o = a - 0x08000000;
			if (a % unit || d.length % unit) return this.reply(0x0D);	// the engine's prog_unit
			if (a < base || (a + d.length > commit.addr + commit.size && this.word(base) !== 0xFFFFFFFF)) return this.reply(0x0F);
			if (!this.flash.subarray(o, o + d.length).every((x) => x === 0xFF)) return this.reply(0x0F);
			this.flash.set(d, o);
			return this.reply(OK);
		}
		return this.reply(0x0B);
	}
}

for (const st of SHORT) {
	const t = TARGETS[st.key], label = t.label;
	const tImage = f4Image(stubJson, st.key);
	const tBoards = boardsOf(st.key);

	test(`the embedded ${label} stub: its checksum, its header, the numbers of ${st.header} and ${st.defs}`, async () => {
		const { createHash } = await import("node:crypto");
		const e = stubJson.targets[st.key];
		assert.equal(createHash("sha256").update(tImage).digest("hex"), e.sha256);
		assert.ok(tImage.length <= 8192);
		const h = f4StubHeader(tImage);
		assert.ok(h && h.target === st.key && h.feeds && !h.feedsIwdg, `the header names the ${label} and feeds the ${t.watchdog}`);
		assert.equal(f4StubHeader(image).target, "stm32f4");
		const src = [st.header, st.defs, ...(st.more || [])].map((f) => readFileSync(f, "utf8")).join("");
		// a define may name another one (GD32_SECTOR_SIZE is the platform's FMC_SECTOR)
		const def = (n) => {
			const v = new RegExp(`#define\\s+${n}\\s+\\(?(0x[0-9A-Fa-f]+u|\\d+u|[A-Z][A-Z0-9_]*)`).exec(src)[1];
			return /^[A-Z]/.test(v) ? def(v) : Number(v.slice(0, -1));
		};
		assert.equal(t.hdrMagic, def(`${st.pfx}STUB_HDR_MAGIC`));
		assert.equal(t.magic, def(`${st.pfx}STUB_MAGIC`));
		assert.equal(st.magic, t.magic);
		assert.equal(e.run, def(`${st.pfx}STUB_RUN_ADDR`));
		assert.equal(e.protocol, def(`${st.pfx}STUB_VERSION`));
		assert.equal(st.sectors()[1].addr - st.sectors()[0].addr, def(`${st.pfx}_SECTOR_SIZE`));
		assert.ok(src.includes(`"${t.hello}"`), "HELLO's name");
	});

	test(`${label}: a loader image of another target is refused before anything is sent`, async () => {
		const dead = { buf: new Uint8Array(0), clear() {}, take: () => new Uint8Array(0), write: async () => { throw new Error("sent"); } };
		const otherLabel = TARGETS[st.other].label;
		for (const gb of tBoards) {
			const s = new F4Stub(dead, { log: quiet, board: fb.f4stub.boards[gb] });
			await assert.rejects(s.enterFromRFoundry(image, () => {}, { entry: stubJson.run }), new RegExp(`STM32F4 loader; this radio takes the ${label}`));
			await assert.rejects(s.enterFromRFoundry(f4Image(stubJson, st.other), () => {}, { entry: stubJson.run }),
				new RegExp(`${otherLabel} loader; this radio takes the ${label}`));
		}
		const s = new F4Stub(dead, { log: quiet, board: fb.f4stub.boards.dm1701 });
		await assert.rejects(s.enterFromRFoundry(tImage, () => {}, { entry: stubJson.run }), new RegExp(`${label} loader; this radio takes the STM32F4`));
	});

	test(`${label} install: the sector at the application base erased first and committed last, bootloader and slot untouched`, async () => {
		for (const gb of tBoards) {
			const b = fb.f4stub.boards[gb];
			const flash = randomBytes(rng(3), (st.kb || 1024) * 1024);
			const before = flash.slice();
			const sim = new ShortSim(flash, st);
			const s = new F4Stub(sim, { log: quiet, board: b });
			await s.hello();
			assert.ok(!s.configured);
			await s.configure();
			assert.ok(s.configured && s.info.appBase === b.app_base, `${gb}: configured, the echo checked`);
			const end = b.owned[b.owned.length - 1][1];
			const img = app(5, 0x30000);
			const sp = (v) => [0, 8, 16, 24].map((k) => (v >>> k) & 0xFF);
			img.set(sp(b.ram_end), 0);	// a stack pointer just past the board's RAM: refused, nothing erased
			await assert.rejects(s.writeImage(b.owned, [[b.app_base, img]]), /not a RAM stack pointer/);
			assert.deepEqual(sim.erased, []);
			img.set(sp(b.ram_end - 4), 0);	// the top of the board's RAM, wherever the chip's RAM lies
			const r = await s.writeImage(b.owned, [[b.app_base, img]]);
			const first = st.sectors().find((x) => x.addr === b.app_base).index;
			assert.equal(sim.erased[0], first, "the commit sector first");
			assert.equal(r.written, (end - b.app_base) / (st.sectors()[1].addr - st.sectors()[0].addr));
			const o = b.app_base - 0x08000000;
			assert.ok(equal(flash.subarray(0, o), before.subarray(0, o)), "the bootloader untouched");
			assert.ok(equal(flash.subarray(end - 0x08000000), before.subarray(end - 0x08000000)), "the flash after the application untouched");
			assert.ok(equal(flash.subarray(o, o + img.length), img));
			assert.deepEqual(await s.writeImage(b.owned, [[b.app_base, img]]), { written: 0, same: r.written }, "the same image again writes nothing");
			await assert.rejects(s.erase(0), /protected region/);
		}
	});

	test(`${label}: a loader left running is taken without a board, its application base from its record`, async () => {
		for (const gb of tBoards) {
			const b = fb.f4stub.boards[gb];
			const flash = randomBytes(rng(3), 0x100000);
			const sim = new ShortSim(flash, st);
			sim.rec = Uint8Array.from(b.record.match(/../g), (x) => parseInt(x, 16));
			const o = b.app_base - 0x08000000;
			flash.set([0, 0, 1, 0x20], o);
			const s = await F4Stub.leftRunning(sim, { log: quiet, board: null });
			assert.ok(s, `${gb}: the loader answers`);
			assert.equal(s.info.boardId, b.stub_id);
			assert.equal(await s.committed(), true);
			flash.fill(0xFF, o, o + 4);
			assert.equal(await s.committed(), false, "the commit word at this radio's application base");
			await assert.rejects(s.restartFirmware(), (e) => e.refusal);
			// another radio of the same chip: refused, nothing sent
			await assert.rejects(F4Stub.leftRunning(sim, { log: quiet, board: { ...b, stub_id: b.stub_id + 100 } }), (e) => e.refusal);
			const other = new F4Stub(sim, { log: quiet, board: { ...b, stub_id: b.stub_id + 100 } });
			await assert.rejects(other.reconnect(), (e) => e.refusal);
		}
	});

	test(`${label}: a port that comes back with two radios plugged in: the one whose loader serves this radio`, async () => {
		const b = fb.f4stub.boards[tBoards[0]];
		const radio = (id) => {
			const sim = new ShortSim(randomBytes(rng(4), 0x100000), st);
			sim.rec = Uint8Array.from(b.record.match(/../g), (x) => parseInt(x, 16));
			sim.rec[0] = id;
			sim.closed = 0;
			sim.close = async () => { sim.closed++; };
			return sim;
		};
		const dead = { buf: new Uint8Array(0), clear() {}, take: () => new Uint8Array(0), write: async () => { throw new Error("gone"); }, close: async () => {} };
		const other = radio(b.stub_id + 100), own = radio(b.stub_id), ports = [other, own], tries = [];
		const s = new F4Stub(dead, { log: quiet, board: b, reopen: async (n) => { tries.push(n); return ports[n % 2]; } });
		await s.reconnect();
		assert.equal(s.s, own);
		assert.deepEqual([other.closed, own.closed], [1, 0], "the other radio's port is closed again");
		assert.deepEqual(tries, [0, 1]);
	});

	test(`${label} board: refuses the HELLO of the STM32F4 and ${TARGETS[st.other].label} stubs, and the other way round`, async () => {
		const otherSt = SHORT.find((x) => x.key === st.other);
		for (const gb of tBoards) {
			const h = vectors.hello.dm1701;
			const s = new F4Stub(replay({ [OP.HELLO]: [h.before] }), { log: quiet, board: fb.f4stub.boards[gb] });
			await assert.rejects(s.hello(), new RegExp(`STM32F4 loader answers; this radio takes the ${label}`));
			const g = new F4Stub(new ShortSim(new Uint8Array((otherSt.kb || 1024) * 1024), otherSt), { log: quiet, board: fb.f4stub.boards[gb] });
			await assert.rejects(g.hello(), new RegExp(`${TARGETS[st.other].label} loader answers; this radio takes the ${label}`));
			const f = new F4Stub(new ShortSim(new Uint8Array((st.kb || 1024) * 1024), st), { log: quiet, board: fb.f4stub.boards.dm1701 });
			await assert.rejects(f.hello(), new RegExp(`${label} loader answers; this radio takes the STM32F4`));
		}
	});
}

test("f4stub: the GD32F30x and AT32F43x maps cover the flash a stub reports, past sector 255", () => {
	const g = gd32Sectors(3072), a = at32Sectors(4032), old = gd32Sectors(1024);
	assert.equal(g.length, 768);
	assert.equal(g[767].addr, 0x082FF000);
	assert.equal(a.length, 1008);
	assert.equal(a[1007].addr, 0x083EF000);
	assert.equal(old.length, 256);	// a stub before the two-byte ERASE reports 1 MB at most
	assert.equal(gd32Sectors(8192).length, 768);	// never past the family's largest
});

test("a rerun that finds every sector in place ends the install: the commit checked, no plan kept, said so", async () => {
	const { radio } = await running("dm1701");
	const owned = fb.f4stub.boards.dm1701.owned;
	const segs = [[APP_BASE, app(8, 0x48000)]];
	const logs = [];
	const s = await enter(radio);
	s.log = (m) => logs.push(m);
	await s.writeImage(owned, segs);
	// as after a stop once the commit word was in: the plan of that install still held
	s.planned.set(APP_BASE, { segs, plan: await s.plan(owned, segs) });
	const res = await s.writeImage(owned, segs);
	assert.deepEqual(res.written, 0);
	assert.equal(s.planned.size, 0, "the next install plans afresh");
	assert.equal(s.mayBeIncomplete(), false);
	assert.ok(logs.some((m) => /already holds this build/.test(m)), logs.join("\n"));
});

test("a build with too little free RAM for the stub: restarted into the BL2's loader, the stub sent there", async () => {
	const { radio } = await running("dm1701", { stubRam: image.length - 1, loaderRam: 0x10000 });
	const s = await enter(radio);
	assert.deepEqual(radio.events.slice(0, 2), ["restart into the loader", "stub (from RadioFoundry)"]);
	assert.ok(s.configured);
	const { radio: old } = await running("dm1701", { stubRam: image.length - 1 });
	await assert.rejects(enter(old), /does not fit RadioFoundry's free RAM/, "no loader: refused, as before");
	assert.deepEqual(old.events, []);
});

test("a reset counts as sent only when the request left whole and the loader didn't refuse it", async () => {
	const { radio } = await running("dm1701");
	const s = await enter(radio);
	const write = s.s.write;
	const reset = () => radio.events.filter((e) => e === "reset").length;
	s.s.write = async () => { throw new Error("The device has been lost."); };
	await assert.rejects(s.resetChip(), /has been lost/);
	assert.equal(s.resetSent, false, "the write failed");
	s.s.write = (d) => write.call(s.s, d.map((b, i) => (i === d.length - 1 ? b ^ 1 : b)));
	await assert.rejects(s.resetChip());
	assert.equal(s.resetSent, false, "damaged on the way: the loader said so");
	assert.equal(reset(), 0);
	s.s.write = async () => {};
	await assert.rejects(s.resetChip(), /no clean reply/);
	assert.equal(s.resetSent, true, "no answer: the reset took the port with it");
	s.s.write = write;
	await s.resetChip().catch(() => {});
	assert.equal(s.resetSent, true);
	assert.equal(reset(), 1);
});
