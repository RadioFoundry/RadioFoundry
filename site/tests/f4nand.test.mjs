// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SPI NAND the GD32F30x and AT32F43x loaders read (docs/spec/stub-gd32f30x.md 5): its size from the ID HELLO
// reports, the whole chip read through the simulated stub (fakegd32.js) with replies that lose bytes, and the backup's
// nand.bin (backup.js readRadio). Run with site/tests/run.sh, or: node --test site/tests/
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { equal } from "../static/js/flasher/bytes.js";
import { randomBytes, rng } from "../static/js/flasher/fake.js";
import { F4Stub, MEM_SPI, OP } from "../static/js/flasher/f4stub.js";
import { nandSize } from "../static/js/flasher/nandparts.js";
import { FakeGd32Stub } from "../static/js/flasher/fakegd32.js";
import { BackupError, readRadio } from "../static/js/flasher/backup.js";
import { OK } from "../static/js/flasher/stub.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fb = JSON.parse(readFileSync(join(DIR, "flash-boards.json"), "utf8"));
const quiet = () => {};
// the boards whose loader record names an SPI NAND, on the GD32F30x (the simulated stub's target)
const NAND = Object.keys(fb.f4stub.boards).filter((id) => fb.f4stub.boards[id].spi_nand && fb.f4stub.boards[id].target === "gd32f30x");
const MB = 0x100000;

async function attached(id, sim) {
	const s = new F4Stub(sim, { log: quiet, board: fb.f4stub.boards[id], nandParts: fb.nand_parts });
	await s.hello();
	await s.configure();
	return s;
}

test("nand: a NAND board carries the driver's part table", () => {
	assert.ok(NAND.length, "no GD32F30x board with an SPI NAND in flash-boards.json");
	const parts = fb.nand_parts;
	assert.ok(parts.some(([m, d, n]) => m === 0x98 && d === 0xC2 && n === 1024), "Kioxia 1 Gbit");
	assert.ok(parts.some(([m, d, n]) => m === 0x98 && d === 0xCB && n === 2048), "Kioxia 2 Gbit");
});

test("nand: the size comes from the ID, never past the record's", () => {
	const parts = [[0x98, 0xC2, 1024], [0xC8, 0xD2, 2048]];
	assert.equal(nandSize("98c200", 256 * MB, parts), 128 * MB);
	assert.equal(nandSize("c8d200", 256 * MB, parts), 256 * MB);
	assert.equal(nandSize("c8d200", 128 * MB, parts), 128 * MB, "a known part larger than the record: the record's");
	assert.equal(nandSize("efaa00", 256 * MB, parts), 256 * MB, "an unknown part: the record's");
	assert.equal(nandSize("98c200", 256 * MB, null), 256 * MB, "no table: the record's");
});

test("nand: HELLO through the loader sizes a 1 Gbit and a 2 Gbit part by their IDs", async () => {
	const id = NAND[0];
	for (const [jedec, want] of [[[0x98, 0xC2, 0], 128 * MB], [[0x98, 0xCB, 0], 256 * MB], [[0xEF, 0xAA, 0], 256 * MB]]) {
		const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 256 * MB, jedec });
		const s = await attached(id, sim);
		assert.equal(s.info.spiSize, want, `ID ${jedec.map((x) => x.toString(16)).join(" ")}`);
	}
});

// The two below are andrewsf's (feat/d8x8-nand-layout, site/tests/stage.test.mjs), on the loader's read alone
test("nand: the read gets through a host that keeps losing bytes of the stub's replies", async () => {
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
	for (let a = 0; a < sim.nandSize; a += 4096) sim.nand[a] = randomBytes(rng(a + 5), 4096);
	const s = await attached(NAND[0], sim);
	// every 5th block reply arrives with a byte changed: more than one in each full pack, never two in a row
	const reply = sim.reply.bind(sim);
	let n = 0;
	sim.reply = (st, body = []) => {
		reply(st, body);
		if (body.length > 4096 && ++n % 5 === 0) sim.buf[sim.buf.length - 1] ^= 1;
	};
	const d = await s.readFlash(0, sim.nandSize, { mem: MEM_SPI });
	for (let a = 0; a < sim.nandSize; a += 4096) assert.ok(equal(d.subarray(a, a + 4096), sim.nand[a]));
	assert.ok(n > 64);
	assert.equal(sim.nandWrites, 0);
});

test("nand: blocks of 0xFF with a few marker bytes come LZ4-compressed, a few dozen bytes each", async () => {
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
	for (let a = 0; a < sim.nandSize; a += 8192) {
		const b = new Uint8Array(4096).fill(0xFF);
		b[0] = 0x5A;
		b[(a >> 4) & 0xFFF] = a & 0xFF;
		sim.nand[a] = b;
	}
	const s = await attached(NAND[0], sim);
	let wire = 0;
	const reply = sim.reply.bind(sim);
	sim.reply = (st, body = []) => {
		wire += body.length;
		reply(st, body);
	};
	const d = await s.readFlash(0, sim.nandSize, { mem: MEM_SPI });
	for (let a = 0; a < sim.nandSize; a += 8192) assert.ok(equal(d.subarray(a, a + 4096), sim.nand[a]), `block 0x${a.toString(16)}`);
	assert.equal(sim.packed, sim.nandSize / 8192);
	assert.ok(wire < sim.nandSize / 8192 * 64, `${wire} bytes on the wire`);
});

// A read record names no address: one left over from a cut-short request, arriving after the drain, passes its own CRC
// and takes the place of the block asked for. Only the radio's sums of what was asked tell
test("nand: a block left over from a cut-short read doesn't stay in the read at another address", async () => {
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
	for (let a = 0; a < sim.nandSize; a += 4096) sim.nand[a] = randomBytes(rng(a + 5), 4096);
	const s = await attached(NAND[0], sim);
	const lines = [];
	s.log = (l) => lines.push(l);
	const reply = sim.reply.bind(sim), write = sim.write.bind(sim);
	let n = 0, first = null, damaged = false, leftOver = false;
	sim.write = async (b) => {
		if (damaged) { damaged = false; leftOver = true; }
		return write(b);
	};
	sim.reply = (st, body = []) => {
		if (leftOver) { leftOver = false; reply(st, first); }
		reply(st, body);
		if (body.length <= 4096) return;
		first ||= [...body];
		if (++n === 11) { sim.buf[sim.buf.length - 1] ^= 1; damaged = true; }
	};
	const d = await s.readFlash(0, sim.nandSize, { mem: MEM_SPI });
	for (let a = 0; a < sim.nandSize; a += 4096) assert.ok(equal(d.subarray(a, a + 4096), sim.nand[a]), `block 0x${a.toString(16)}`);
	assert.ok(lines.some((l) => /saved wrong/.test(l)), lines.join("\n"));
});

// A debug link that serves no codeplug areas: readRadio's own reads fail quietly
const link = { cpsRead: async () => { throw new Error("no"); }, cpsClose: async () => {}, chip: async () => ({ flashKb: 1024 }) };
const board = { app_base: 0x08006000, flash_end: 0x08100000 };
const radio = { backup: { spi_size: 0 } };

test("nand: the backup saves the whole NAND the loader reports as nand.bin", async () => {
	const nand = randomBytes(rng(3), 0x20000);
	const calls = [];
	const reader = {
		id: "f4-loader", used: true, spiSize: nand.length, open: async () => true, close: async () => {}, abort: async () => {},
		read: async (mem, addr, n) => { calls.push([mem, addr, n]); return { data: nand.slice(addr, addr + n), complete: true }; },
	};
	const parts = await readRadio(link, board, radio, { what: { internal: false, spi: "none", security: false, nand: true }, readers: [reader] });
	const p = parts.find((x) => x.what === "nand");
	assert.ok(p && p.file === "nand.bin" && p.complete && equal(p.data, nand));
	assert.deepEqual(calls, [["spi", 0, nand.length]]);
});

test("nand: without the loader the backup of the NAND fails, it doesn't save a partial one", async () => {
	await assert.rejects(readRadio(link, board, radio, { what: { internal: false, spi: "none", security: false, nand: true }, readers: [] }), BackupError);
});

// An install over the radio's own BL2 (f4stub.js keepStage): the application alone is written, from its own
// sector, its first word last. Cut short, the stage stays whole, the firmware reads as incomplete, and the next run
// finishes
test("BL2 kept: the application alone is written, and a cut-short install leaves the stage whole", async () => {
	const id = NAND[0], b = fb.f4stub.boards[id], base = b.app_base, size = 0x4000, o = base - 0x08000000;
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(7), 0x100000), nandSize: 0x40000 });
	const fs = { size, head: "52464232" };	// a made-up BL2 signature, then a reset vector inside the stage
	sim.flash.set([0x52, 0x46, 0x42, 0x32, ...[0, 8, 16, 24].map((k) => ((base + 0x101) >>> k) & 0xFF)], o);
	const stage = sim.flash.slice(o, o + size);
	const image = (seed) => {
		const img = randomBytes(rng(seed), 0x20000);
		img.set(stage);
		img.set([0x00, 0x10, 0x00, 0x20], size);	// the application's stack pointer behind the stage
		return img;
	};
	const appSector = (base + size - 0x08000000) / 0x1000;	// the simulated stub's 4 KB sectors
	const s = await attached(id, sim);
	const img = image(8);
	sim.erased = [];
	await s.writeImage(b.owned, [[base, img]], { bl2: fs });
	assert.equal(sim.erased[0], appSector, "the application's sector erased first");
	assert.equal(Math.min(...sim.erased), appSector, "nothing of the stage erased");
	assert.ok(equal(sim.flash.subarray(o, o + img.length), img));

	const img2 = image(9);
	const write = sim.write.bind(sim);
	let programs = 0;
	sim.write = async (f) => {
		if (f[1] === OP.PROGRAM && ++programs > 3) throw new Error("cable pulled");
		return write(f);
	};
	await assert.rejects(s.writeImage(b.owned, [[base, img2]], { bl2: fs }));
	sim.write = write;
	assert.ok(equal(sim.flash.subarray(o, o + size), stage), "the stage whole");
	assert.equal(sim.word(base + size), 0xFFFFFFFF, "the application not committed");
	const again = await attached(id, sim);	// a new page: it knows nothing of the kept stage
	assert.equal(await again.committed(fs), false, "a new page doesn't take the stage for the firmware");
	await again.writeImage(b.owned, [[base, img2]], { bl2: fs });
	assert.ok(equal(sim.flash.subarray(o, o + img2.length), img2) && (await again.committed()), "the next run commits");
});

// A progress draw over the kept stage swaps the loader's record for the stage's and back (f4stub.js draw). A reply
// lost on the way costs that step of the bar; the application's record must be back before the next write
test("BL2 kept: a DRAW whose reply is lost skips that step of the bar, and the install goes on; a stub gone silent stops it", async () => {
	const id = NAND[0], b = fb.f4stub.boards[id], base = b.app_base, size = 0x4000, o = base - 0x08000000;
	for (const gone of [false, true]) {
		const sim = new FakeGd32Stub({ flash: randomBytes(rng(7), 0x100000), nandSize: 0x40000 });
		const fs = { size, head: "52464232" };
		sim.flash.set([0x52, 0x46, 0x42, 0x32, ...[0, 8, 16, 24].map((k) => ((base + 0x101) >>> k) & 0xFF)], o);
		const stage = sim.flash.slice(o, o + size);
		const img = randomBytes(rng(8), 0x20000);
		img.set(stage);
		img.set([0x00, 0x10, 0x00, 0x20], size);
		const s = await attached(id, sim);
		const write = sim.write.bind(sim);
		const drawnAt = [];
		let lost = 0;
		sim.write = async (f) => {
			if (gone && lost) return;
			if (f[1] !== OP.DRAW) return write(f);
			if (!lost++) return;	// the first draw's reply never comes
			drawnAt.push(sim.base());
			return sim.reply(OK);
		};
		sim.erased = [];
		const run = s.writeImage(b.owned, [[base, img]], { bl2: fs });
		if (gone) {
			await assert.rejects(run);
			assert.deepEqual(sim.erased, [], "stopped before the first erase");
			continue;
		}
		await run;
		assert.ok(drawnAt.length && s.screen, "the screen is tried again at the next step");
		assert.ok(drawnAt.every((a) => a === base), "each draw with the stage's record");
		assert.equal(sim.base(), base + size, "the application's record back after the last one");
		assert.ok(equal(sim.flash.subarray(o, o + img.length), img) && (await s.committed()), "the install finished");
	}
});
