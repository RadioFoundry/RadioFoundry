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
import { F4Stub, GFX, MEM_SPI, OP, SCREEN_FACTORY } from "../static/js/flasher/f4stub.js";
import { nandSize } from "../static/js/flasher/nandparts.js";
import { FrameError, Stub, UncommittedError, keepWriting } from "../static/js/flasher/stub.js";
import { FakeGd32Radio, FakeGd32Stub } from "../static/js/flasher/fakegd32.js";
import { BackupError, makeBundle, openBundle, readRadio } from "../static/js/flasher/backup.js";
import { f4LoaderReader } from "../static/js/flasher/readers.js";
import { Link } from "../static/js/flasher/link.js";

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

test("nand: a backup through the loader names in backup.json what it couldn't read", async () => {
	const f4b = fb.f4stub.boards[NAND[0]], json = JSON.parse(readFileSync(join(DIR, "f4-stub.json"), "utf8"));
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
	for (let a = 0; a < sim.nandSize; a += 4096) sim.nand[a] = randomBytes(rng(a + 5), 4096);
	const port = new FakeGd32Radio({ stub: sim, running: true, ram: 0x8000 });
	const make = () => f4LoaderReader(new Link(port), { stubJson: async () => json, reopen: async () => port, board: f4b, nandParts: fb.nand_parts });
	const what = { internal: false, spi: "none", security: false, nand: true };
	const whole = (await readRadio(link, board, radio, { what, readers: [make()] })).find((x) => x.what === "nand");
	assert.ok(whole.complete && whole.doubtful === 0);
	for (let a = 0; a < sim.nandSize; a += 4096) assert.ok(equal(whole.data.subarray(a, a + 4096), sim.nand[a]));

	port.mode = "firmware";
	sim.busyAt.add(0x5000);
	const reader = make();
	const parts = await readRadio(link, board, radio, { what, readers: [reader] });
	assert.equal(parts.find((x) => x.what === "nand").doubtful, 4096);
	assert.match(reader.log("v1"), /blocks not read: 0x00005000/);
	const { meta } = await openBundle(await makeBundle({ radio: { board: NAND[0], name: "x" }, firmware_now: { kind: "rfoundry" } }, parts));
	const p = meta.parts.find((x) => x.what === "nand");
	assert.equal(p.complete, false);
	assert.deepEqual(p.unread, ["0x00005000"]);
});

test("nand: a backup whose radio went away and didn't come back says so, and the page has nothing to wait for", async () => {
	const f4b = fb.f4stub.boards[NAND[0]], json = JSON.parse(readFileSync(join(DIR, "f4-stub.json"), "utf8"));
	const what = { internal: false, spi: "none", security: false, nand: true };
	const backup = async (progress, opts = {}) => {
		const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
		const port = new FakeGd32Radio({ stub: sim, running: true, ram: 0x8000 });
		const write = port.write.bind(port);
		port.write = async (b) => {
			if (port.lost) throw new DOMException("The device has been lost.", "NetworkError");
			return write(b);
		};
		const reader = f4LoaderReader(new Link(port), { stubJson: async () => json, reopen: async () => { if (port.lost) throw new Error("no port"); return port; },
			board: f4b, nandParts: fb.nand_parts, reconnectMs: 50, ...opts });
		const away = [];
		reader.onAway = (x) => away.push(x);
		let resets = 0;	// stub frames once the progress hook acted (port.acted): the debug link's before don't count
		const sent = port.write;
		port.write = async (b) => {
			if (port.acted && b[0] === 0x02 && b[1] === OP.RESET) resets++;
			return sent(b);
		};
		const failed = await readRadio(link, board, radio, { what, readers: [reader], progress: (part, d) => progress(port, sim, d) }).then(() => null, (e) => e);
		return { reader, away, failed, resets };
	};
	const lost = await backup((port, sim, d) => { if (d >= 0x10000) port.acted = port.lost = true; });
	assert.match(lost.failed?.message || "", /stopped answering at 0x[0-9A-F]{8} and didn't come back/);
	assert.deepEqual([lost.away, lost.reader.used, lost.reader.returning], [[true], true, false]);
	// an error with the radio still there: it is restarted into RadioFoundry, and the page waits for that
	const other = await backup((port, sim, d) => {
		if (d < 0x10000) return;
		port.acted = true;
		throw new Error("the page failed");
	});
	assert.match(other.failed?.message || "", /the page failed/);
	assert.deepEqual([other.reader.used, other.reader.returning], [true, true]);
	assert.ok(other.resets > 0, "restarted into RadioFoundry");
	// another radio answers after the line came back: it isn't restarted, and the page waits for nothing
	let swapped = false;
	const swap = await backup((port, sim, d) => {
		if (d < 0x10000 || swapped) return;
		swapped = port.acted = port.lost = true;
		sim.uid = sim.uid.map((x) => x ^ 1);
		setTimeout(() => { port.lost = false; }, 100);
	});
	assert.match(swap.failed?.message || "", /another radio answers/);
	assert.deepEqual([swap.reader.returning, swap.resets], [false, 0]);
});

test("nand: the loader's reader reads an SPI NAND whole, never a part of it", async () => {
	const f4b = fb.f4stub.boards[NAND[0]], json = JSON.parse(readFileSync(join(DIR, "f4-stub.json"), "utf8"));
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: 0x40000 });
	const port = new FakeGd32Radio({ stub: sim, running: true, ram: 0x8000 });
	const reader = f4LoaderReader(new Link(port), { stubJson: async () => json, reopen: async () => port, board: f4b, nandParts: fb.nand_parts });
	assert.equal(await reader.open(), true);
	await assert.rejects(reader.read("spi", 0x1000, 0x1000), /an SPI NAND is read whole/);
	await reader.close();
});

test("nand: without the loader the backup of the NAND fails, it doesn't save a partial one", async () => {
	await assert.rejects(readRadio(link, board, radio, { what: { internal: false, spi: "none", security: false, nand: true }, readers: [] }), BackupError);
});

// An install on a radio that holds RadioFoundry's BL2 (f4stub.js parts): the BL2's own sectors first, only when the
// image's BL2 differs, then the application from its own sector, with the bar on the BL2's screen. A stop between the
// two leaves the old application under the new BL2, both committed; cut short in the application, the BL2 stays whole
// and the next run finishes
test("BL2 on the radio: the BL2 first and only when it changed, then the application", async () => {
	const id = NAND[0], b = fb.f4stub.boards[id], base = b.app_base, size = 0x4000, o = base - 0x08000000;
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(7), 0x100000), nandSize: 0x40000 });
	const fs = { size, head: "00c00020" };	// the BL2's signature (its stack pointer), then a reset vector inside the BL2
	sim.flash.set([0x00, 0xC0, 0x00, 0x20, ...[0, 8, 16, 24].map((k) => ((base + 0x101) >>> k) & 0xFF)], o);
	sim.flash.set(new TextEncoder().encode("BGF1"), o + 0x40);	// its screen (boot/boot_gfx.h)
	const stage = sim.flash.slice(o, o + size);
	const image = (seed, bl2 = stage) => {
		const img = randomBytes(rng(seed), 0x20000);
		img.set(bl2);
		img.set([0x00, 0x10, 0x00, 0x20], size);	// the application's stack pointer behind the BL2
		return img;
	};
	const sector = (a) => (a - 0x08000000) / 0x1000;	// the simulated stub's 4 KB sectors
	const appSector = sector(base + size), stageSectors = [0, 1, 2, 3].map((k) => sector(base) + k);
	const s = await attached(id, sim);
	const img = image(8);
	const steps = [];
	sim.erased = [];
	await s.writeImage(b.owned, [[base, img]], { bl2: fs, progress: (d, t) => steps.push(Math.floor((d * 100) / t)) });
	assert.equal(sim.erased[0], appSector, "the application's sector erased first");
	assert.ok(!sim.erased.some((i) => stageSectors.includes(i)), "the BL2 the image carries is the radio's: not erased");
	assert.ok(equal(sim.flash.subarray(o, o + img.length), img));
	const bars = sim.draws.map((d) => d.at(-1));
	assert.deepEqual(sim.draws[0].slice(0, 3), [GFX.START, GFX.SCREEN, SCREEN_FACTORY], "the updating screen");
	assert.deepEqual(bars, [...new Set(bars)].sort((x, y) => x - y), "the bar by the percent, never back");
	assert.equal(bars.at(-1), 100);
	assert.deepEqual(steps, [...new Set(steps)].sort((x, y) => x - y), "progress by the percent of the bytes");
	assert.ok(steps.length > 20 && steps.at(-1) === 100, `progress in small steps (${steps.length})`);

	// a new BL2 and a new application: the BL2's sectors, then the application's
	const bl2 = stage.slice();
	bl2.set([1, 2, 3, 4], 0x1100);
	const img3 = image(10, bl2);
	sim.erased = [];
	await s.writeImage(b.owned, [[base, img3]], { bl2: fs });
	const firstApp = sim.erased.findIndex((i) => !stageSectors.includes(i));
	assert.ok(firstApp > 0 && sim.erased.slice(0, firstApp).every((i) => stageSectors.includes(i)) &&
		!sim.erased.slice(firstApp).some((i) => stageSectors.includes(i)), `the BL2's sectors first (${sim.erased})`);
	assert.ok(equal(sim.flash.subarray(o, o + img3.length), img3) && (await s.committed()), "both in, committed");

	// a stop between the two: the new BL2 committed over the old application, still committed; the rerun writes the
	// application alone
	const bl2b = stage.slice();
	bl2b.set([5, 6, 7, 8], 0x1100);
	const img4 = image(11, bl2b);
	const write0 = sim.write.bind(sim);
	sim.write = async (f) => {
		if (f[1] === OP.ERASE && !stageSectors.includes(f[6])) throw new Error("cable pulled");
		return write0(f);
	};
	await assert.rejects(s.writeImage(b.owned, [[base, img4]], { bl2: fs }));
	sim.write = write0;
	assert.ok(equal(sim.flash.subarray(o, o + size), bl2b) && equal(sim.flash.subarray(o + size, o + img3.length), img3.subarray(size)),
		"a stop between the parts: the new BL2 over the old application");
	const between = await attached(id, sim);
	assert.ok(await between.committed(fs), "both committed: the radio starts the old application under the new BL2");
	sim.erased = [];
	await between.writeImage(b.owned, [[base, img4]], { bl2: fs });
	assert.ok(sim.erased.length && !sim.erased.some((i) => stageSectors.includes(i)) && equal(sim.flash.subarray(o, o + img4.length), img4),
		`the rerun writes the application alone (${sim.erased})`);

	const img2 = image(9, bl2);
	const write = sim.write.bind(sim);
	let programs = 0;
	sim.write = async (f) => {
		if (f[1] === OP.PROGRAM && ++programs > 3) throw new Error("cable pulled");
		return write(f);
	};
	await assert.rejects(s.writeImage(b.owned, [[base, img2]], { bl2: fs }));
	sim.write = write;
	assert.ok(equal(sim.flash.subarray(o, o + size), bl2), "the BL2 whole");
	assert.equal(sim.word(base + size), 0xFFFFFFFF, "the application not committed");
	const again = await attached(id, sim);	// a new page: it knows nothing of the install that stopped
	assert.equal(await again.committed(fs), false, "a new page doesn't take the BL2 for the firmware");
	// a link check that fails here is no "nothing was erased": the application is missing behind a whole BL2
	const failing = await attached(id, sim);
	failing.checkLink = Stub.prototype.checkLink;
	failing.linkBlocks = async () => { throw new FrameError("frame checksum"); };
	const err = await keepWriting(failing, () => failing.writeImage(b.owned, [[base, img2]], { bl2: fs })).catch((e) => e);
	assert.ok(err instanceof UncommittedError && failing.mayBeIncomplete() && !/nothing was erased/.test(err.message), String(err));
	// the application still cut short and a new BL2: the BL2 committed doesn't make the radio complete, so a link lost
	// before the application's first erase still says so
	const bl2c = stage.slice();
	bl2c.set([9, 9, 9, 9], 0x1100);
	const late = await attached(id, sim);
	let stageErased = false;
	sim.write = async (f) => {
		if (f[1] === OP.ERASE && stageSectors.includes(f[6])) stageErased = true;
		if (f[1] === OP.CONFIG && stageErased) throw new Error("cable pulled");
		return write(f);
	};
	await assert.rejects(late.writeImage(b.owned, [[base, image(12, bl2c)]], { bl2: fs }));
	sim.write = write;
	assert.ok(stageErased && equal(sim.flash.subarray(o, o + size), bl2c), "the new BL2 in");
	assert.equal(late.mayBeIncomplete(), true, "the application is still cut short");
	await again.writeImage(b.owned, [[base, img2]], { bl2: fs });
	assert.ok(equal(sim.flash.subarray(o, o + img2.length), img2) && (await again.committed()), "the next run commits");
});

// A progress draw while the application is written swaps the part's record for the board's own and back (f4stub.js
// draw). A reply lost on the way, to the DRAW or to a CONFIG around it, costs at most that step of the bar; the
// application's record must be back before the next write
test("BL2 on the radio: a draw whose reply is lost skips that step of the bar, and the install goes on; a stub gone silent stops it", async () => {
	const id = NAND[0], b = fb.f4stub.boards[id], base = b.app_base, size = 0x4000, o = base - 0x08000000;
	// lose: the requests of the first draws whose reply never comes (the stub does each one), counted from the first draw's
	// CONFIG: 0 that CONFIG, 1 the DRAW, 2 the CONFIG after it
	for (const [lose, gone] of [[0, false], [1, false], [2, false], [1, true]]) {
		const sim = new FakeGd32Stub({ flash: randomBytes(rng(7), 0x100000), nandSize: 0x40000 });
		const fs = { size, head: "00c00020" };
		sim.flash.set([0x00, 0xC0, 0x00, 0x20, ...[0, 8, 16, 24].map((k) => ((base + 0x101) >>> k) & 0xFF)], o);
		sim.flash.set(new TextEncoder().encode("BGF1"), o + 0x40);
		const img = randomBytes(rng(8), 0x20000);
		img.set(sim.flash.subarray(o, o + size));	// the radio's BL2: the application is the only part
		img.set([0x00, 0x10, 0x00, 0x20], size);
		const s = await attached(id, sim);
		const write = sim.write.bind(sim), draw = s.draw.bind(s);
		let n = -1, lost = false;
		s.draw = async (cmds) => {
			if (n < 0) n = 0;
			return draw(cmds);
		};
		sim.write = async (f) => {
			if (gone && lost) return;
			await write(f);
			if (n >= 0 && n++ === lose) {
				lost = true;
				sim.clear();
			}
		};
		sim.erased = [];
		const run = s.writeImage(b.owned, [[base, img]], { bl2: fs });
		const what = `reply ${lose} lost`;
		if (gone) {
			await assert.rejects(run);
			assert.deepEqual(sim.erased, [], "stopped before the first erase");
			continue;
		}
		await run;
		assert.ok(lost && s.screen && s.screenOn, `${what}: the screen is tried again at the next step`);
		assert.equal(sim.draws.at(-1).at(-1), 100, `${what}: the bar reaches the end`);
		assert.equal(sim.base(), base + size, `${what}: the application's record back after the last draw`);
		assert.ok(equal(sim.flash.subarray(o, o + img.length), img) && (await s.committed()), `${what}: the install finished`);
	}
});

// The cable gone during a draw leaves the loader with the board's own record, not the part's: the reconnect puts the
// part's back, so the install carries on through the same loader instead of being refused as not configured
test("BL2 on the radio: an install stopped in the middle of a draw carries on once the loader answers again", async () => {
	const id = NAND[0], b = fb.f4stub.boards[id], base = b.app_base, size = 0x4000, o = base - 0x08000000;
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(7), 0x100000), nandSize: 0x40000 });
	const fs = { size, head: "00c00020" };
	sim.flash.set([0x00, 0xC0, 0x00, 0x20, ...[0, 8, 16, 24].map((k) => ((base + 0x101) >>> k) & 0xFF)], o);
	sim.flash.set(new TextEncoder().encode("BGF1"), o + 0x40);
	const img = randomBytes(rng(8), 0x20000);
	img.set(sim.flash.subarray(o, o + size));
	img.set([0x00, 0x10, 0x00, 0x20], size);
	const s = await attached(id, sim);
	const write = sim.write.bind(sim), reconnect = s.reconnect.bind(s);
	let gone = false, stops = 0;
	sim.write = async (f) => {
		if (gone) return;
		if (f[1] === OP.DRAW && sim.erased.length > 4 && !stops) {	// past the first erase, the board's record in
			gone = true;
			stops++;
			return;
		}
		await write(f);
	};
	s.reconnect = async () => {
		gone = false;
		return reconnect();
	};
	sim.erased = [];
	await keepWriting(s, () => s.writeImage(b.owned, [[base, img]], { bl2: fs }));
	assert.equal(stops, 1);
	assert.ok(equal(sim.flash.subarray(o, o + img.length), img) && (await s.committed(fs)), "the install finished");
	assert.equal(sim.base(), base + size);
});
