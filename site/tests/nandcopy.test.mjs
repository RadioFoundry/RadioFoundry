// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The copy of a whole SPI NAND (nandcopy.js) from the simulated GD32F30x stub (fakegd32.js) through a port that does what
// ports and cables have done to it: replies cut short as a browser on macOS cuts them, lost, late and sent twice, a
// loader that stops, a cable pulled, a page in the background, and a chip with bad blocks.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { concat, equal, toHex } from "../static/js/flasher/bytes.js";
import { randomBytes, rng } from "../static/js/flasher/fake.js";
import { F4Stub, MEM_SPI, OP } from "../static/js/flasher/f4stub.js";
import { FakeGd32Stub } from "../static/js/flasher/fakegd32.js";
import { NandCopy, copyNand, listedBad } from "../static/js/flasher/nandcopy.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fb = JSON.parse(readFileSync(join(DIR, "flash-boards.json"), "utf8"));
const ID = Object.keys(fb.f4stub.boards).find((id) => fb.f4stub.boards[id].spi_nand && fb.f4stub.boards[id].target === "gd32f30x");
const BLOCK = 4096;
const BAD_PAGES = 0x20000020;	// GD32STUB_BAD_PAGES (stub/gd32f30x/gd32stub_header.h)
// The client's waits for a reply run FAST times as fast here
const FAST = 25;
const WAITS = { reply: 1000, gap: 15, quiet: 2, quietCable: 4, away: 300, look: 5 };

// The port between the page and the simulated stub: a link.js stream. reply(bytes, op, n) gives what arrives of the nth
// request's reply: bytes, or [bytes, ms late]. ownUsb: the radio's own USB port, else a cable
class Port {
	constructor(sim, { reply = (b) => b, ownUsb = true } = {}) {
		Object.assign(this, { sim, onReply: reply, buf: new Uint8Array(0), lost: false, lineErrors: 0, requests: [], dead: false, closed: 0 });
		this.port = { getInfo: () => (ownUsb ? { usbVendorId: 0x1FC9, usbProductId: 0x0094 } : { usbVendorId: 0x0403 }) };
	}
	clear() { this.buf = new Uint8Array(0); }
	take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; }
	async close() { this.closed++; }
	async write(f) {
		if (this.lost) throw new DOMException("The device has been lost.", "NetworkError");
		this.requests.push(f[1]);
		if (this.dead) return;
		this.sim.clear();
		await this.sim.write(f);
		const r = this.onReply(this.sim.buf.slice(), f[1], this.requests.length, f);
		if (Array.isArray(r)) setTimeout(() => { this.buf = concat(this.buf, r[0]); }, r[1]);
		else if (r?.length) this.buf = concat(this.buf, r);
	}
}

// What a browser on macOS leaves of a reply when nothing empties the port's input queue in time: 1024 bytes, each 0xFF
// taking two
function macos(b) {
	let k = 0;
	for (let room = 1024; k < b.length && (room -= b[k] === 0xFF ? 2 : 1) >= 0;) k++;
	return b.slice(0, k);
}

// A NAND of `blocks` blocks as the radio's: blank ones, data that doesn't compress, and headers followed by 0xFF
function chip(blocks, opts = {}) {
	const sim = new FakeGd32Stub({ flash: randomBytes(rng(1), 0x100000), nandSize: blocks * BLOCK, ...opts });
	for (let i = 0; i < blocks; i++) {
		if (i % 4 === 0) continue;
		const b = i % 4 === 3 ? new Uint8Array(BLOCK).fill(0xFF) : randomBytes(rng(i + 5), BLOCK);
		if (i % 4 === 3) b.set(randomBytes(rng(i), 10));
		sim.nand[i * BLOCK] = b;
	}
	return sim;
}

const contents = (sim) => concat(...Array.from({ length: sim.nandSize / BLOCK }, (_, i) => sim.nand[i * BLOCK] || new Uint8Array(BLOCK).fill(0xFF)));

async function start(sim, opts = {}) {
	const port = new Port(sim, opts), lines = [];
	const s = new F4Stub(port, { log: (l) => lines.push(l), board: fb.f4stub.boards[ID], reopen: opts.reopen });
	s.readExact = (n, ms) => F4Stub.prototype.readExact.call(s, n, ms / FAST);
	s.drain = (quiet, limit) => F4Stub.prototype.drain.call(s, Math.min(quiet ?? 5, 5), limit);
	const keep = port.onReply;
	port.onReply = (b) => b;
	await s.hello();
	await s.configure();
	port.onReply = keep;
	port.requests.length = 0;
	const copy = new NandCopy(s.info.spiSize, { uid: toHex(sim.uid) });
	const run = (more = {}) => copyNand(s, copy, { waits: WAITS, ...more });
	return { s, port, copy, run, lines };
}

const same = (copy, sim) => equal(copy.data, contents(sim));

test("nand copy: a clean line reads in long requests, with progress that only grows and reaches the end", async () => {
	const sim = chip(64), { copy, run, port } = await start(sim);
	const seen = [];
	await run({ progress: (d, n) => seen.push([d, n]) });
	assert.ok(copy.whole && same(copy, sim));
	assert.ok(seen.every(([d, n], i) => n === sim.nandSize && (!i || d >= seen[i - 1][0])) && seen.at(-1)[0] === sim.nandSize);
	assert.equal(copy.stats.cut + copy.stats.late, 0);
	assert.ok(port.requests.filter((op) => op === OP.READ).length <= 9, "eight blocks a request");
	assert.equal(sim.nandWrites, 0);
});

test("nand copy: a port that cuts every long reply, as a browser on macOS can, still gives the whole chip", async () => {
	const sim = chip(200), { copy, run, port } = await start(sim, { reply: macos });
	await run();
	assert.ok(copy.whole && same(copy, sim));
	assert.ok(copy.stats.cut > 0);
	assert.ok(copy.stats.cut < 12, `${copy.stats.cut} cut replies: the copy stays with short reads once cuts keep coming`);
	assert.ok(port.requests.includes(OP.PEEK));
});

test("nand copy: a loader without short NAND reads gets through when some of its replies arrive whole", async () => {
	const sim = chip(48, { version: 1 }), r = rng(9);
	let ofNand = 0;		// PEEKs with the memory byte
	const { copy, run } = await start(sim, { reply: (b, op, n, f) => {
		ofNand += op === OP.PEEK && f.length === 6 + 7;
		return op === OP.READ && r() % 2 ? macos(b) : b;
	} });
	await run();
	assert.ok(copy.whole && same(copy, sim));
	assert.equal(ofNand, 0);
});

test("nand copy: replies lost, damaged, late and sent twice never leave a wrong block", async () => {
	for (const seed of [1, 2, 3, 4]) {
		const r = rng(seed), sim = chip(96);
		const { copy, run, s } = await start(sim, { reply: (b, op) => {
			const k = r() % 24;
			if (k === 0) return null;
			if (k === 1) return b.slice(0, Math.floor(b.length / 2));
			if (k === 2) return [b, 10 + (r() % 60)];		// after the page gave up, or in the middle of a later reply
			if (k === 3) return concat(b, b);
			if (k === 4 && b.length > 20) { b[b.length >> 1] ^= 0x10; return b; }
			if (k === 5) return concat(new Uint8Array([0xFF]), b);	// a byte held back from the reply before
			return b;
		} });
		await run({ waits: { ...WAITS, away: 5000 } });
		assert.ok(copy.finished && same(copy, sim), `seed ${seed}: ${copy.report(s)}`);
		assert.deepEqual(copy.unread, []);
	}
});

// A READ record names no address: one still on its way when the next request goes out carries its own valid checksum
test("nand copy: a block left over from a cut-short request doesn't pass for another", async () => {
	const sim = chip(64);
	let left = null, n = 0;
	const { copy, run } = await start(sim, { reply: (b, op) => {
		if (left) { const l = left; left = null; return concat(l, b); }
		if (op === OP.READ && ++n === 3) { left = b.slice(-4109); return b.slice(0, 300); }
		return b;
	} });
	await run();
	assert.ok(copy.whole && same(copy, sim));
	assert.equal(copy.stats.cut + copy.stats.late > 0, true);
});

test("nand copy: a loader that stops answering in the middle: the copy waits, says so, and goes on where it was", async () => {
	const sim = chip(64), away = [];
	const { copy, run, port, s } = await start(sim, { reply: (b, op, n) => { if (n === 8) port.dead = true; return b; } });
	let asked = 0;
	const at = [];
	await run({ onAway: (x) => { away.push(x); at.push(copy.done); }, reattach: async () => {
		if (++asked < 3) throw new Error("not back yet");
		port.dead = false;
		await s.hello();
	} });
	assert.deepEqual(away, [true, false]);
	assert.ok(at[0] > 0, "not from the start again");
	assert.equal(copy.stats.reconnects, 1);
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: a cable pulled comes back as another port, through the loader's own way to reconnect", async () => {
	const sim = chip(64);
	let second = null;
	const { copy, run, port, s } = await start(sim, { reply: (b, op, n) => { if (n === 9) { port.lost = true; return null; } return b; },
		reopen: async () => (second = new Port(sim)) });
	await run();
	assert.ok(second && s.s === second, "the new port");
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: a radio that doesn't come back ends the try, and the next one carries on; another radio is refused", async () => {
	const sim = chip(64);
	const { copy, run, port, s } = await start(sim, { reply: (b, op, n) => { if (n === 9) port.dead = true; return b; } });
	const gone = async () => { throw new Error("no port"); };
	await assert.rejects(run({ reattach: gone, waits: { ...WAITS, away: 30 } }), /stopped answering at 0x[0-9A-F]{8} and didn't come back/);
	const kept = copy.done;
	assert.ok(kept > 0 && kept < copy.size && !copy.finished);
	port.dead = false;
	port.onReply = (b) => b;
	const uid = sim.uid;
	sim.uid = uid.map((x) => x ^ 1);
	port.dead = true;
	await assert.rejects(run({ reattach: async () => { port.dead = false; await s.hello(); } }), (e) => /another radio answers/.test(e.message) && e.refusal && e.other);
	sim.uid = uid;
	const first = [];
	await run({ progress: (d) => first.push(d) });
	assert.ok(first[0] >= kept - 8 * BLOCK, "carries on, with at most one request read again");
	assert.equal(copy.stats.runs, 3);
	assert.ok(copy.whole && same(copy, sim));
});

// A stub on another radio already answers when the copy goes on: nothing went away, so nothing else would notice
test("nand copy: going on, it checks first that the radio is the one it was started with, before the loader is set up for it", async () => {
	const sim = chip(64), { copy, run, port, s } = await start(sim);
	const stop = new AbortController();
	await assert.rejects(run({ signal: stop.signal, progress: (d) => { if (d > 20 * BLOCK) stop.abort(); } }), /stopped/);
	const kept = copy.done, uid = sim.uid;
	sim.uid = uid.map((x) => x ^ 1);
	s.configured = false;
	port.requests.length = 0;
	await assert.rejects(run(), /another radio answers/);
	assert.equal(copy.done, kept, "nothing of the other radio's is in the copy");
	assert.ok(!port.requests.includes(OP.CONFIG) && !port.requests.includes(OP.READ), "its memory chip's pins weren't driven");
	sim.uid = uid;
	await run();
	assert.ok(copy.whole && same(copy, sim));
});

// The PEEK of the loader's count of failed ECC pages
const asksCount = (f) => f[1] === OP.PEEK && ((f[6] << 24) | (f[7] << 16) | (f[8] << 8) | f[9]) >>> 0 === BAD_PAGES;

test("nand copy: a count of failed pages that never comes at the end stops the copy, and the next try asks only for that", async () => {
	const sim = chip(64), { copy, run, port } = await start(sim);
	let asked = 0;
	port.onReply = (b, op, n, f) => (copy.done === copy.size && asksCount(f) && ++asked < 200 ? null : b);
	await assert.rejects(run(), /count of failed pages: no clean read/);
	assert.ok(asked < 200, "it gave up by itself");
	assert.deepEqual([copy.done, copy.finished, copy.unread], [copy.size, false, []]);
	port.onReply = (b) => b;
	await run();
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: what came of one block is never saved for another after a lost connection", async () => {
	const sim = chip(8), { copy, run, port, s } = await start(sim);
	// the count after block 0 doesn't come at first, block 1 then arrives wrong, the radio goes away and block 1 is no
	// longer given
	let damaged = false, held = 0;
	port.onReply = (b, op, n, f) => {
		if (copy.done === BLOCK && asksCount(f) && held < 4) { held++; return null; }
		if (op === OP.SUMS && copy.done === BLOCK) {
			damaged = true;
			b[6] ^= 1;
			b[4] = b.subarray(6).reduce((x, y) => (x + y) & 0xFF, 0);
			return b;
		}
		if (damaged && copy.stats.cut && op !== OP.SUMS) port.dead = true;
		return port.dead ? null : b;
	};
	await run({ reattach: async () => {
		port.dead = false;
		port.onReply = (b) => b;
		sim.busyAt.add(BLOCK);
		await s.hello();
	} });
	assert.deepEqual(copy.unread, [BLOCK]);
	assert.ok(copy.data.subarray(BLOCK, 2 * BLOCK).every((x) => x === 0xFF), "nothing came of it");
	assert.ok(equal(copy.data.subarray(0, BLOCK), contents(sim).subarray(0, BLOCK)), "block 0 was looked at before, and kept");
	assert.ok(copy.events.some((l) => /one block asked for/.test(l)), copy.events.join("\n"));
});

test("a reply that trickles in is given up on", async () => {
	const s = { buf: new Uint8Array(0), take(n) { const o = this.buf.slice(0, n); this.buf = this.buf.slice(n); return o; } };
	const drip = setInterval(() => { s.buf = concat(s.buf, new Uint8Array(1)); }, 20);
	const t = Date.now();
	const got = await F4Stub.prototype.readSteady.call({ s }, 400, 250);
	clearInterval(drip);
	assert.ok(got.length < 400 && Date.now() - t < 2000, `${got.length} bytes in ${Date.now() - t} ms`);
});

test("nand copy: Stop ends it, and it carries on later", async () => {
	const sim = chip(64), { copy, run } = await start(sim);
	const stop = new AbortController();
	await assert.rejects(run({ signal: stop.signal, progress: (d) => { if (d > 20 * BLOCK) stop.abort(); } }), /stopped/);
	assert.ok(!copy.finished && copy.done > 20 * BLOCK);
	await run();
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: the same radio whose memory now reads as another size is refused, and the copy kept", async () => {
	const sim = chip(64), { copy, run, s } = await start(sim);
	const stop = new AbortController();
	await assert.rejects(run({ signal: stop.signal, progress: (d) => { if (d > 20 * BLOCK) stop.abort(); } }), /stopped/);
	const kept = copy.done, size = sim.nandSize;
	sim.nandSize = 2 * size;
	s.configured = false;
	await assert.rejects(run(), (e) => /memory now reads as/.test(e.message) && e.refusal && !e.other);
	assert.equal(copy.done, kept);
	sim.nandSize = size;
	s.configured = false;
	await run();
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: a radio that goes away each time at the same block stops the copy there", async () => {
	const sim = chip(64), at = 16 * BLOCK;
	// a request of the NAND that takes in that block
	const takes = (f) => {
		const a = ((f[6] << 24) | (f[7] << 16) | (f[8] << 8) | f[9]) >>> 0;
		const n = f[1] === OP.READ ? f[10] * BLOCK : f[1] === OP.SUMS ? ((f[10] << 8) | f[11]) * BLOCK : f[1] === OP.PEEK && f[12] === MEM_SPI ? (f[10] << 8) | f[11] : 0;
		return a <= at && at < a + n;
	};
	const { copy, run, port, s } = await start(sim, { reply: (b, op, n, f) => {
		if (takes(f)) { port.dead = true; return null; }
		return b;
	} });
	let back = 0;
	const reattach = async () => {
		if (++back > 8) throw Object.assign(new Error("still at it"), { refusal: true });
		port.dead = false;
		await s.hello();
	};
	await assert.rejects(run({ reattach }), /stops answering each time at 0x00010000/);
	assert.ok(copy.done <= at && copy.done > at - 8 * BLOCK);
	assert.ok(back >= 4 && back <= 6, `three times back at the block, then the fourth loss there is the end (${back})`);
});

test("nand copy: Stop during a block read in short pieces ends it before the next piece", async () => {
	const sim = chip(64), { copy, run, port } = await start(sim, { reply: macos });
	const stop = new AbortController();
	let peeks = 0, after = -1;
	const cut = port.onReply;
	port.onReply = (b, op, ...rest) => {
		if (op === OP.PEEK && b.length > 64 && ++peeks === 3) { stop.abort(); after = port.requests.length; }
		return cut(b, op, ...rest);
	};
	await assert.rejects(run({ signal: stop.signal }), /stopped/);
	assert.ok(after > 0, "the copy read a block in short pieces");
	assert.equal(port.requests.length, after, "no request after Stop");
	port.onReply = cut;
	await run();
	assert.ok(copy.whole && same(copy, sim));
});

test("nand copy: a block the chip never gives is listed, not passed over in silence, and the rest is read", async () => {
	const sim = chip(64), { copy, run, s } = await start(sim);
	sim.busyAt.add(21 * BLOCK);
	await run();
	assert.deepEqual(copy.unread, [21 * BLOCK]);
	assert.ok(copy.finished && !copy.whole);
	assert.match(copy.report(s), /blocks not read: 0x00015000/);
	const want = contents(sim);
	want.fill(0xFF, 21 * BLOCK, 22 * BLOCK);
	assert.ok(equal(copy.data, want));
});

test("nand copy: a block the chip never gives, just before one with ECC failures, is listed and the copy goes on", { timeout: 20000 }, async () => {
	const sim = chip(64), { copy, run } = await start(sim);
	sim.busyAt.add(2 * BLOCK);
	sim.eccAt.add(3 * BLOCK);
	await run();
	assert.ok(copy.finished);
	assert.deepEqual(copy.unread, [2 * BLOCK]);
	assert.deepEqual(copy.ecc, [[3 * BLOCK, 4 * BLOCK]], "the errors are the next block's alone");
});

test("nand copy: a chip that answers no read any more is an error, not a file of 0xFF", async () => {
	const sim = chip(400), { run } = await start(sim);
	for (let i = 30; i < 400; i++) sim.busyAt.add(i * BLOCK);
	await assert.rejects(run(), /didn't answer, as at 256 places before it/);
});

test("nand copy: pages whose ECC failed are read as they are and listed, also over a lost connection", async () => {
	const sim = chip(64), { copy, run, port, s } = await start(sim);
	sim.eccAt.add(40 * BLOCK);
	await run();
	assert.ok(copy.finished && !copy.whole && same(copy, sim));
	assert.deepEqual(copy.ecc, [[40 * BLOCK, 41 * BLOCK]], "the one block, though it was read in a request of eight");
	assert.equal(copy.doubtful, BLOCK);
	assert.match(copy.report(s), /ranges with bit errors the chip can't correct: 0x/);
	// the loader started again counts from 0, and the block with the errors was read just before it went
	const c = new NandCopy(copy.size, { uid: copy.uid });
	let went = false;
	port.onReply = (b, op, n, f) => {
		if (!went && c.done > 40 * BLOCK && f[1] === OP.PEEK) { went = port.dead = true; return null; }
		return b;
	};
	await copyNand(s, c, { waits: WAITS, reattach: async () => { sim.badPages = 0; port.dead = false; await s.hello(); } });
	assert.ok(went && c.ecc.length === 1 && c.ecc[0][0] <= 40 * BLOCK && c.ecc[0][1] > 40 * BLOCK);
});

// A bad-block table (spi-nand-bbt.md) in copy 0 of block 0: [bad, replacement] pairs
const ERASE = 0x20000;
function table(pairs, { count = pairs.length, mark = 0x55 } = {}) {
	const t = new Uint8Array(BLOCK).fill(0xFF);
	pairs.forEach(([b, r], i) => { t[2 * i] = b & 0xFF; t[2 * i + 1] = b >> 8; t[0xFA + 2 * i] = r & 0xFF; t[0xFB + 2 * i] = r >> 8; });
	t[0x1F4] = mark;
	t[0x1F5] = 0;
	t[0x1F6] = count;
	t[0x1F7] = 0;
	return t;
}

test("nand copy: the chip's bad-block table is read as the spec says, and one a reader can't trust lists nothing", () => {
	const blk0 = (...copies) => { const d = new Uint8Array(ERASE).fill(0xFF); copies.forEach((c, k) => d.set(c.subarray(0, 0x400), k * 0x400)); return d; };
	assert.deepEqual(listedBad(blk0(table([[3, 384], [768, 385]])), 1024 * ERASE), [3, 768]);
	// the current copy is the last of the first run of written ones
	assert.deepEqual(listedBad(blk0(table([[3, 384]]), table([[3, 384], [9, 386]])), 1024 * ERASE), [3, 9]);
	assert.deepEqual(listedBad(blk0(table([[3, 384]], { mark: 0xFF })), 1024 * ERASE), [], "no table");
	assert.deepEqual(listedBad(blk0(table([[3, 384]])).subarray(0, 0x1F0), 1024 * ERASE), [], "no whole copy of the table");
	assert.deepEqual(listedBad(blk0(table([[3, 384]], { count: 126 })), 1024 * ERASE), [], "a count over 125");
	assert.deepEqual(listedBad(blk0(table([[3, 2000]])), 1024 * ERASE), [], "a block outside the chip");
});

test("nand copy: errors in blocks the chip's table lists are named apart, and don't make the copy doubtful", async () => {
	const sim = chip(96), { copy, run, s } = await start(sim);
	sim.nand[0] = table([[2, 1]]);
	for (let a = 2 * ERASE; a < 3 * ERASE; a += BLOCK) sim.eccAt.add(a);
	sim.eccAt.add(2 * ERASE - BLOCK);	// and the last 4 KB of block 1, which the table doesn't list
	await run();
	assert.ok(same(copy, sim));
	assert.deepEqual(copy.bad, [2]);
	assert.equal(copy.doubtful, BLOCK);
	assert.ok(!copy.whole);
	const log = copy.report(s);
	assert.match(log, /bad blocks in the chip's table: 2 \(0x00040000\)/);
	assert.match(log, /blocks of 128 KB that may differ from the radio's: 1 4 KB \(its last 4 KB\)\n/);
	sim.eccAt.delete(2 * ERASE - BLOCK);
	const c = new NandCopy(copy.size, { uid: copy.uid });
	await copyNand(s, c, { waits: WAITS });
	assert.ok(c.whole && c.doubtful === 0 && c.ecc.length, "only listed blocks had errors");
	assert.match(c.report(s), /may differ from the radio's: none/);
	// a table in a block 0 that read with errors isn't trusted, nor one in a block 0 that isn't all read
	sim.eccAt.add(BLOCK);
	const d = new NandCopy(copy.size, { uid: copy.uid });
	await copyNand(s, d, { waits: WAITS });
	assert.deepEqual(d.bad, []);
	sim.eccAt.delete(BLOCK);
	sim.busyAt.add(BLOCK);
	const e = new NandCopy(copy.size, { uid: copy.uid });
	await copyNand(s, e, { waits: WAITS });
	assert.deepEqual([e.unread, e.bad], [[BLOCK], []]);
	// nor one whose ECC failures aren't counted yet, though it is saved
	const f = new NandCopy(copy.size);
	f.data.set(table([[2, 1]]));
	f.done = ERASE;
	assert.deepEqual(f.bad, []);
	f.looked = ERASE;
	assert.deepEqual(f.bad, [2]);
});

test("nand copy: the log groups whole blocks with errors into runs", async () => {
	const sim = chip(160), { copy, run, s } = await start(sim);
	for (let a = 2 * ERASE; a < 4 * ERASE; a += BLOCK) sim.eccAt.add(a);
	sim.eccAt.add(ERASE + 5 * BLOCK);
	await run();
	assert.deepEqual(copy.ecc, [[ERASE + 5 * BLOCK, ERASE + 6 * BLOCK], [2 * ERASE, 4 * ERASE]]);
	assert.match(copy.report(s), /may differ from the radio's: 1 4 KB, 2-3 whole\n/);
});

test("nand copy: a page in the background, whose timers run late, reads the same copy", async (t) => {
	// the browser runs a hidden page's timers once a second: here 40 ms, on every timer
	const real = globalThis.setTimeout;
	globalThis.document = { hidden: true };
	globalThis.setTimeout = (f, ms, ...a) => real(f, Math.max(ms || 0, 40), ...a);
	t.after(() => { globalThis.setTimeout = real; delete globalThis.document; });
	const sim = chip(24);
	let n = 0;
	const { copy, run, s } = await start(sim, { reply: (b, op) => (op === OP.READ && ++n % 3 === 0 ? macos(b) : b) });
	await run();
	assert.ok(copy.whole && same(copy, sim));
	assert.ok(copy.stats.hidden > 0);
	assert.match(copy.report(s), /page in the background/);
});

test("nand copy: a 2 Gbit chip is copied to its last block", async () => {
	const sim = chip(8, { jedec: [0x98, 0xCB, 0] });
	const size = 256 << 20;
	sim.nandSize = size;
	sim.nand[size - BLOCK] = randomBytes(rng(77), BLOCK);
	const { s, copy, port } = await start(sim);
	assert.equal(copy.size, size);
	copy.done = copy.looked = size - 32 * BLOCK;	// the blank middle, taken as read
	await copyNand(s, copy, { waits: WAITS });
	assert.ok(copy.finished && equal(copy.data.subarray(size - BLOCK), sim.nand[size - BLOCK]));
	assert.ok(port.requests.length < 40);
});

test("nand copy: the log says what happened, with no unique ID in it", async () => {
	const sim = chip(200), { copy, run, lines, s } = await start(sim, { reply: macos });
	await run();
	const text = copy.report(s, "v1");
	assert.match(text, /^RadioFoundry web installer v1: backup of the data memory\nbrowser: .*\nloader: GD32F30x, version 2, .*own USB port\nmemory: /);
	assert.match(text, /replies cut short: [1-9]/);
	assert.match(text, /frame short \(\d+ of \d+ bytes\)/);
	assert.ok(!text.toLowerCase().includes(copy.uid));
	assert.ok(lines.length < 40);
});

test("nand copy: a READ of several blocks cut short after the loader counted an ECC failure lists only the block that had it", async () => {
	const sim = chip(64);
	sim.eccAt.add(21 * BLOCK);
	let reads = 0;
	// the third READ asks for blocks 16 to 23: the loader reads all eight, and the reply stops inside block 17
	const { copy, run } = await start(sim, { reply: (b, op) => (op === OP.READ && ++reads === 3 ? b.slice(0, BLOCK + 2000) : b) });
	await run();
	assert.ok(reads > 3 && copy.finished && same(copy, sim));
	assert.deepEqual(copy.ecc, [[21 * BLOCK, 22 * BLOCK]]);
});

test("nand copy: blocks the chip's table lists don't count toward the limit of blocks not read", { timeout: 60000 }, async () => {
	const sim = chip(24 * 32);
	const listed = [2, 3, 4, 5, 6, 7, 8, 9, 10];	// nine: 288 blocks of 4 KB, past the limit of 256
	sim.nand[0] = table(listed.map((b, i) => [b, 12 + i]));
	for (const b of listed) for (let a = b * ERASE; a < (b + 1) * ERASE; a += BLOCK) sim.busyAt.add(a);
	const { copy, run } = await start(sim);
	await run();
	assert.ok(copy.finished);
	assert.equal(copy.unread.length, listed.length * 32);
	assert.deepEqual(copy.bad, listed);
	assert.equal(copy.doubtful, 0);
});
