// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The K22F cable route (k22stub.js on f4stub.js's client) against stub/f4stub.py (fixtures from site/tests/fixtures.py)
// and the simulated radio (fakehid.js FakeHidRFoundry): the board record and HELLO byte for byte, CONFIG accepted and
// refused, no write before CONFIG, the hand-over from RadioFoundry, installs that erase what f4stub.py erases and leave the
// flash it leaves, the sector shared with the codec, changed sectors only, a failed verify, a pulled cable, the restart
// and the SPI flash floor. Nothing here has run on a radio. Run with site/tests/run.sh, or: node --test site/tests/

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { createHash } from "node:crypto";

import { fromHex, toHex } from "../static/js/flasher/bytes.js";
import { f4Image, f4StubEntry, F4Stub, K22_RUN, K22_SECTOR, MEM_SPI, REC_LEN, TARGETS } from "../static/js/flasher/f4stub.js";
import { k22Segments, k22Install } from "../static/js/flasher/k22stub.js";
import { FakeHidRFoundry, k22Boards } from "../static/js/flasher/fakehid.js";
import { Link, probe } from "../static/js/flasher/link.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const bin = (n) => new Uint8Array(readFileSync(join(DIR, n)));
const sha = (b) => createHash("sha256").update(b).digest("hex");
const fb = json("flash-boards.json");
const stubJson = json("f4-stub.json");
const entry = f4StubEntry(stubJson, "k22f"), image = f4Image(stubJson, "k22f"), T = TARGETS.k22f;
const fx = json("k22.json");
const quiet = () => {};
const LAST = 0x7F000;			// the last sector: the radio's own data
const BOARD = fx.board;			// the board the fixtures install on (the target's first, as FakeHidRFoundry's default)
const B = fb.f4stub.boards[BOARD];
const sector = (radio, i) => radio.flash.subarray(i * K22_SECTOR, (i + 1) * K22_SECTOR);

async function enter(radio, opts = {}) {
	const s = new F4Stub(radio.serialStream(), { log: quiet, board: B, reopen: async () => radio.serialStream(), ...opts });
	await s.enterFromRFoundry(image, () => {}, { entry: entry.run });
	return s;
}

// The fake's stub answers a raw request with these bytes (status, body hex)
function ask(radio, op, payload = new Uint8Array(0)) {
	let out = new Uint8Array(0);
	radio.stubFeed(new Uint8Array([0x02, op, payload.length >> 8, payload.length & 0xFF, payload.reduce((a, x) => (a + x) & 0xFF, 0), 0x03, ...payload]),
		(b) => { out = new Uint8Array([...out, ...b]); });
	return { status: out[1], body: toHex(out.subarray(6)) };
}

function app(seed, n) {
	const d = new Uint8Array(n);
	for (let i = 0; i < n; i++) d[i] = (i * seed + (i >> 9)) & 0xFF;
	d.set([0xF0, 0xFE, 0x00, 0x20], 0);	// 0x2000FEF0
	return d;
}

test("the K22F data in the flasher tables is f4stub.py's", () => {
	assert.equal(B.record, fx.record);
	assert.equal(B.target, "k22f");
	assert.equal(B.record.length, REC_LEN * 2);
	assert.equal(entry.run, K22_RUN);
	assert.equal(sha(image), entry.sha256);
	assert.ok(image.length <= 8192, "fits RadioFoundry's staging buffer");
	assert.ok(new TextDecoder("latin1").decode(image).includes(T.hello), "the stub's HELLO name is in the image");
	assert.equal(T.sectors(512).length, 128);
	assert.deepEqual(k22Boards(fb), [BOARD]);
});

test("the simulated stub answers HELLO and CONFIG byte for byte as f4stub.py's fake", async () => {
	const radio = new FakeHidRFoundry(fb);
	radio.mode = "stub";
	const h = fx.hello;
	assert.deepEqual(ask(radio, 0x01), h.before);
	const bad = fromHex(B.record);
	bad.set([0, 0, 0, 0], 4);
	assert.deepEqual(ask(radio, 0x14, bad), h.refused);
	assert.deepEqual(ask(radio, 0x10, new Uint8Array([9, ...fromHex(T.magic.toString(16))])), h.erase_before);
	assert.deepEqual(ask(radio, 0x14, fromHex(B.record)), h.config);
	assert.deepEqual(ask(radio, 0x01), h.after);
});

test("hand-over: the stub adopts RadioFoundry's port or comes back on a new one; unconfigured until CONFIG", async () => {
	for (const adopt of [true, false]) {
		const radio = new FakeHidRFoundry(fb, { adopt });
		const s = await enter(radio);
		assert.equal(s.info.flashKb, 512);
		assert.equal(s.info.version, 1);
		assert.equal(s.info.adopted, adopt);
		assert.equal(s.configured, false);
		assert.equal(s.info.spiSize, 0, "no SPI flash before a record");
		assert.deepEqual(radio.events, ["stub (from RadioFoundry)"]);
	}
	const radio = new FakeHidRFoundry(fb, { stubEntry: false });
	await assert.rejects(enter(radio), /CONFIG_STUB_ENTRY/);
	assert.equal(radio.mode, "rfoundry");
	// the STM32F4 client refuses the K22F stub's HELLO
	const r2 = new FakeHidRFoundry(fb);
	const f4 = new F4Stub(r2.serialStream(), { log: quiet });
	await assert.rejects(f4.enterFromRFoundry(image, () => {}, { entry: entry.run }), /this radio takes the STM32F4 one/);
});

test("CONFIG: accepted with its echo checked, refused when the stub won't take it, and no write before it", async () => {
	const radio = new FakeHidRFoundry(fb);
	const s = await enter(radio);
	await assert.rejects(s.erase(9), /not configured/, "the page refuses before sending");
	await assert.rejects(s.writeImage(B.owned, [[B.app_base, app(3, 5000)]]), /not configured/);
	assert.ok(!radio.events.some((e) => /^(erase|program)/.test(e)));
	s.configured = true;	// past the page's own check: the stub refuses with status 0x11
	await assert.rejects(s.erase(9), (e) => e.status === 0x11 && /no board configuration/.test(e.message));
	assert.equal(s.configured, false);
	await s.configure();
	assert.ok(s.configured);
	assert.equal(toHex(s.info.record), B.record);
	assert.equal(s.info.spiSize, 0x200000);
	assert.deepEqual(radio.events.slice(-1), ["config"]);
	await s.configure();
	assert.equal(radio.events.filter((e) => e === "config").length, 1, "an echoed record is not sent again");
	// a record the stub refuses (a different application base): nothing written
	const r2 = new FakeHidRFoundry(fb);
	const bad = { ...B, record: B.record.slice(0, 8) + "00000000" + B.record.slice(16), app_base: 0 };
	const s2 = await enter(r2, { board: bad });
	s2.board = bad;
	await assert.rejects(s2.configure(), /refused the .+'s board record/);
	assert.equal(s2.configured, false);
	// a stub that takes a record but echoes another one
	const r3 = new FakeHidRFoundry(fb);
	const s3 = await enter(r3);
	r3.hello = () => new Uint8Array([...FakeHidRFoundry.prototype.hello.call(r3).slice(0, -1), 0x01]);
	await assert.rejects(s3.configure(), /did not take/);
});

test("installs erase what f4stub.py erases and leave the flash it leaves", async () => {
	const radio = new FakeHidRFoundry(fb);
	radio.flash.set(bin("k22_flash.bin"));
	const s = await enter(radio);
	for (const [i, want] of fx.installs.entries()) {
		const data = bin(want.image);
		const segs = k22Segments(B, data);
		assert.deepEqual(segs.map(([a, d]) => [a, d.length, sha(d)]), want.segments, want.image);
		const before = radio.events.length;
		const kept = [];
		const r = await k22Install(s, data, { onKept: async (sec) => kept.push(sec) });
		const erased = radio.events.slice(before).filter((e) => e.startsWith("erase")).map((e) => Number(e.slice(6)));
		assert.deepEqual(erased, want.erased, want.image);
		assert.deepEqual([r.written, r.same], [want.written, want.same], want.image);
		assert.equal(sha(radio.flash), want.flash_sha256, want.image);
		if (i === 0) {
			// the application alone: sector 85 holds its end and the codec's start, read back and kept
			assert.deepEqual(kept.map((k) => k.index), [85]);
			assert.equal(sha(kept[0].kept), sha(bin("k22_flash.bin").subarray(85 * K22_SECTOR, 86 * K22_SECTOR)));
		}
	}
});

test("the application alone keeps the codec; the same image again writes nothing; a change writes only its sectors", async () => {
	const radio = new FakeHidRFoundry(fb);
	const codec = radio.flash.slice(B.codec[0], LAST);
	const loader = radio.flash.slice(0, B.app_base), last = sector(radio, 127).slice();
	const s = await enter(radio);
	const img = app(3, 300000);
	await k22Install(s, img);
	assert.deepEqual(radio.flash.subarray(B.app_base, B.app_base + img.length), img);
	assert.deepEqual(radio.flash.slice(B.codec[0], LAST), codec, "the codec area untouched");
	assert.deepEqual(radio.flash.slice(0, B.app_base), loader, "the loader untouched");
	assert.deepEqual(sector(radio, 127), last, "the last sector untouched");
	assert.ok(radio.flash.subarray(B.app_base + img.length, B.codec[0]).every((x) => x === 0xFF), "the old tail erased");
	const n = radio.events.length;
	assert.deepEqual(await k22Install(s, img), { written: 0, same: 82 });
	assert.equal(radio.events.length, n, "nothing erased or programmed");
	const img2 = img.slice();
	img2.fill(0x5A, 100000, 101000);
	const r = await k22Install(s, img2);
	assert.deepEqual(radio.events.slice(n).filter((e) => e.startsWith("erase")), ["erase 4", "erase 28"]);
	assert.equal(r.written, 2);
	assert.deepEqual(radio.flash.subarray(B.app_base, B.app_base + img2.length), img2);
	// an application that reaches into the codec area, one without a stack pointer, one below the loader's end
	await assert.rejects(k22Install(s, app(3, B.codec[0] - B.app_base + 0x800)), /runs to/);
	await assert.rejects(s.writeImage(B.owned, [[B.app_base, app(3, 0x52000)]]), /outside the flash the firmware owns/);
	await assert.rejects(k22Install(s, new Uint8Array(64)), /stack pointer/);
	await assert.rejects(s.writeImage(B.owned, [[0x2000, app(3, 64)]]), /outside the flash/);
	const merged = new Uint8Array(B.codec_image_end - B.app_base - 0x800).fill(0xFF);
	merged.set(img);
	await assert.rejects(k22Install(s, merged), /runs to/, "an image ending inside the codec area");
});

test("a failed verify aborts before the commit: the loader finds no application", async () => {
	const radio = new FakeHidRFoundry(fb, { badAt: 0x20123 });
	const s = await enter(radio);
	await assert.rejects(k22Install(s, app(5, 300000)), /verify before the commit: sector\(s\) 32 differ/);
	assert.equal(radio.word(B.app_base), 0xFFFFFFFF, "not committed");
	assert.ok(!radio.events.includes("reset"));
	radio.powerOn();
	assert.equal(radio.mode, "loader", "the radio starts in its loader, where update mode is");
});

test("a pulled cable leaves nothing committed; a second run completes; the restart starts RadioFoundry", async () => {
	const radio = new FakeHidRFoundry(fb, { cutAfter: 10 });
	let s = await enter(radio);
	const img = app(7, 300000);
	await assert.rejects(k22Install(s, img), /lost/);
	assert.equal(radio.word(B.app_base), 0xFFFFFFFF);
	radio.cutAfter = null;
	s = new F4Stub(radio.serialStream(), { log: quiet, board: B });
	assert.ok(await s.attach(), "the stub still answers");
	await k22Install(s, img);
	assert.deepEqual(radio.flash.subarray(B.app_base, B.app_base + img.length), img);
	await s.resetChip();
	assert.equal(radio.mode, "rfoundry");
	assert.equal(radio.events.at(-1), "reset");
	const p = await probe(new Link(radio.serialStream()));
	assert.equal(p.board, fb.boards[BOARD].debuglink_names[0]);
});

test("SPI flash: the radio's first megabyte is never written", async () => {
	const radio = new FakeHidRFoundry(fb);
	const s = await enter(radio);
	await s.configure();
	const all = await s.readFlash(0, 0x200000, { mem: MEM_SPI });
	const low = all.slice();
	low.fill(0, 0x3000, 0x3010);
	assert.deepEqual(await s.spiWrite(low, 0), { written: 0, same: 512 }, "left as the radio has it");
	assert.deepEqual(radio.spi, all);
	const upper = all.slice(0x100000);
	upper.fill(0, 0x11000, 0x11020);
	assert.deepEqual(await s.spiWrite(upper, 0x100000), { written: 1, same: 255 });
	assert.deepEqual(radio.spi.subarray(0x100000), upper);
});
