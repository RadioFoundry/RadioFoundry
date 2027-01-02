// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A copy of a radio's whole SPI NAND through its loader (f4stub.js), for a backup that takes ten minutes and more. The
// copy (NandCopy) outlives a stop: copyNand goes on from the last block saved, after a lost reply, a computer that
// slept, or a cable pulled and plugged in. A new try of the backup starts a new copy.
//
// A browser on macOS loses the end of a long reply on the radio's own USB port (adapter.js SHORT_REPLY), more often the
// more 0xFF it holds, and a READ record names no address, so one left over from a request cut short can pass for
// another block. After any failure the next blocks are therefore read one at a time against the radio's own checksum
// of that address (proven), on such a port in short PEEKs where the loader has them (F4Stub.peeksNand). The more often
// replies are cut, the longer the copy stays with those.
//
// What can't be read stops nothing and is never hidden: the block is kept as 0xFF, or as last read, and listed (unread),
// and so is each block in which the chip's ECC gave up (ecc). The loader counts those pages over a whole READ, so a
// read of several blocks whose count went up is read again one block at a time. Blocks the chip's own bad-block table
// lists (spi-nand-bbt.md, read from the copy's block 0) are named apart: their data lives in a replacement block. No DOM
// here, so the Node tests can use it.

import { be32, concat, crc32, sleep, toHex } from "./bytes.js";
import { SHORT_REPLY } from "./adapter.js";
import { BLOCK, MEM_SPI, OP } from "./f4stub.js";
import { FrameError, StubError, isTransport } from "./stub.js";

const FLASHERR = 0x10;		// the loader's answer when the chip stays busy
const PACK = 8;			// blocks per READ while replies come whole
const HOLD_MAX = 256, SOON = 64;	// blocks read as proven after a cut: doubled each time the next cut comes within SOON long replies
const TRIES = 8, BUSY_TRIES = 3;	// of one block, before it is listed as unread
const ASKS = 2;			// times a short request is sent again within one of those tries: a loader gone silent is noticed soon
const UNREAD_MAX = 256;		// 1 MB outside the chip's listed bad blocks: past that it isn't a few bad blocks
const AWAY_TRIES = 3;		// connections lost at one block, before the copy stops there
const EVENTS_MAX = 2000, SHOWN = 20;	// events kept for the log to save; of those shown on the page
// ms: the wait for a reply to begin; without another byte in the middle of one, on the radio's own USB port (the loader
// sends it in one go); for the line to be quiet after a failure, there and on a cable; how long a radio that went away
// is waited for, and between two looks
export const WAITS = { reply: 2000, gap: 250, quiet: 100, quietCable: 500, away: 180000, look: 1000 };

// Bytes a second, for an estimate before the copy starts: a radio's whole 128 MB in 641 s through the GD32F30x loader,
// every reply whole
export const NAND_RATE = 200 * 1024;

const hex8 = (n) => "0x" + n.toString(16).toUpperCase().padStart(8, "0");

// The bad-block table in physical block 0 (spi-nand-bbt.md): 128 KB blocks, copies of 0x1F8 bytes 0x400 apart
const ERASE = 0x20000, BBT = { copies: 125, step: 0x400, size: 0x1F8, reps: 0x0FA, mark: 0x1F4, count: 0x1F6 };

// The block numbers the current copy of the table lists as bad, or [] where data holds no table that a reader may trust
export function listedBad(data, size = data.length) {
	let cur = -1;
	while (cur + 1 < BBT.copies && (cur + 1) * BBT.step + BBT.size <= data.length && data[(cur + 1) * BBT.step + BBT.mark] === 0x55) cur++;
	if (cur < 0) return [];
	const at = cur * BBT.step, n = data[at + BBT.count], blocks = Math.floor(size / ERASE);
	if (n > BBT.copies) return [];
	const u16 = (o) => data[o] | (data[o + 1] << 8);
	const bad = [];
	for (let i = 0; i < n; i++) {
		const b = u16(at + 2 * i), r = u16(at + BBT.reps + 2 * i);
		if (b >= blocks || r >= blocks) return [];
		bad.push(b);
	}
	return [...new Set(bad)].sort((x, y) => x - y);
}
const stopped = () => new StubError("stopped");

export class NandCopy {
	// uid: the radio's unique ID (hex), which every later connection must have
	constructor(size, { uid = "" } = {}) {
		this.size = size;
		this.uid = uid;
		this.data = new Uint8Array(size);
		this.done = 0;		// every byte below is saved, or listed in unread
		this.looked = 0;	// and every byte below this was looked at for ECC failures too
		this.unread = [];	// block addresses
		this.ecc = [];		// [start, end) of reads in which a page had more bit errors than the chip corrects
		this.stats = { runs: 0, ms: 0, cut: 0, late: 0, proven: 0, reconnects: 0, hidden: 0 };
		this.events = [];
	}

	// a new copy of the radio on stub (configured, an F4Stub)
	static async of(stub) {
		return new NandCopy(stub.info.spiSize, { uid: stub.t.uid ? toHex(await stub.peek(stub.t.uid, 12)) : "" });
	}

	get finished() { return this.looked === this.size; }
	get whole() { return this.finished && !this.doubtful; }
	// the blocks the chip's own table lists as bad, once block 0 is saved without an error
	get bad() {
		if (this.looked < ERASE || this.unread.some((a) => a < ERASE) || this.ecc.some(([a]) => a < ERASE)) return [];
		return listedBad(this.data.subarray(0, ERASE), this.size);
	}
	// 4 KB blocks not read, or read with errors, outside the listed bad blocks
	doubtfulBlocks() {
		const bad = new Set(this.bad), out = new Set();
		for (const [from, to] of this.ecc) for (let a = from; a < to; a += BLOCK) out.add(a);
		for (const a of this.unread) out.add(a);
		return [...out].filter((a) => !bad.has(Math.floor(a / ERASE))).sort((x, y) => x - y);
	}
	// bytes that may differ from the radio's
	get doubtful() { return this.doubtfulBlocks().length * BLOCK; }

	put(block) {
		this.data.set(block, this.done);
		this.done += BLOCK;
	}

	// Back to what was looked at: the loader that counted the ECC failures of the rest may be gone
	rewind() {
		this.done = this.looked;
		this.unread = this.unread.filter((a) => a < this.done);
	}

	// The log to save: what happened and when, no memory contents and no unique ID. stub: the F4Stub it was read through;
	// site: the page's version
	report(stub, site = "") {
		const s = this.stats, i = stub.info || {};
		return [`RadioFoundry web installer ${site}: backup of the data memory`,
			`browser: ${globalThis.navigator?.userAgent || "unknown"}`,
			`loader: ${stub.t.label}, version ${i.version}, memory chip ${i.spiId || "unknown"}, ${stub.ownUsb() ? "the radio's own USB port" : "a cable"}`,
			`memory: ${this.size / 0x100000} MB, saved up to ${hex8(this.done)}`,
			`time: ${Math.round(s.ms / 1000)} s in ${s.runs} run(s)`,
			`replies cut short: ${s.cut}; not answered: ${s.late}; blocks read one at a time: ${s.proven}`,
			`connections lost and found again: ${s.reconnects}; failures while the page was in the background: ${s.hidden}`,
			`blocks not read: ${this.unread.map(hex8).join(" ") || "none"}`,
			`ranges with bit errors the chip can't correct: ${this.ecc.map(([a, b]) => `${hex8(a)}-${hex8(b - 1)}`).join(" ") || "none"}`,
			`bad blocks in the chip's table: ${this.bad.map((b) => `${b} (${hex8(b * ERASE)})`).join(" ") || "none"}`,
			`blocks of 128 KB that may differ from the radio's: ${this.byErase() || "none"}`,
			"", ...this.events].join("\n") + "\n";
	}

	// The doubtful 4 KB blocks by erase block: whole ones in runs, the others with how much of them, and whether that is
	// a block's last 4 KB alone, where some radios' own firmware writes marks after the data
	byErase() {
		const doubtful = this.doubtfulBlocks(), kb = new Map();
		for (const a of doubtful) kb.set(Math.floor(a / ERASE), (kb.get(Math.floor(a / ERASE)) || 0) + BLOCK / 1024);
		const parts = [];
		const lastOnly = new Set(doubtful.filter((a) => a % ERASE === ERASE - BLOCK));
		let run = null;
		for (const [b, n] of [...kb].sort((x, y) => x[0] - y[0])) {
			const whole = n === ERASE / 1024;
			if (whole && run && run[1] === b - 1) { run[1] = b; continue; }
			if (run) parts.push(run[0] === run[1] ? `${run[0]} whole` : `${run[0]}-${run[1]} whole`);
			run = null;
			if (whole) run = [b, b];
			else parts.push(`${b} ${n} KB${n === BLOCK / 1024 && lastOnly.has((b + 1) * ERASE - BLOCK) ? " (its last 4 KB)" : ""}`);
		}
		if (run) parts.push(run[0] === run[1] ? `${run[0]} whole` : `${run[0]}-${run[1]} whole`);
		return parts.join(", ");
	}
}

// Read on from copy.done to the end. progress(done, total); signal stops it, and so does an error: the copy keeps what it
// has. The error has gone set when the radio went away and didn't come back, other when another radio answers. onAway(true) while the radio doesn't
// answer, onAway(false) once it does; reattach(stub): how to reach it again (default F4Stub.reconnect)
export async function copyNand(stub, copy, { progress = () => {}, signal, onAway = () => {}, reattach = (s) => s.reconnect(), waits: over = {} } = {}) {
	const waits = { ...WAITS, ...over };
	const own = stub.ownUsb(), t0 = Date.now(), end = copy.size;
	const hidden = () => !!globalThis.document?.hidden;
	const event = (text) => {
		const line = `${((copy.stats.ms + Date.now() - t0) / 1000).toFixed(1)} s ${text}`;
		if (copy.events.length < EVENTS_MAX) copy.events.push(line);
		if (copy.events.length <= SHOWN) stub.log(line);
		if (copy.events.length === SHOWN) stub.log("more of these are only in the log you can save");
	};

	// one block, whatever is still on its way from before: the radio's checksum of this address comes after all of that
	let last = null;
	const proven = async (a) => {
		const sum = await stub.request(OP.SUMS, concat(be32(a), new Uint8Array([0, 1, MEM_SPI])), { timeout: waits.reply, retries: ASKS });
		if (sum.length !== 5) throw new FrameError(`checksum reply of ${sum.length} bytes`);
		const block = new Uint8Array(BLOCK).fill(0xFF);
		if (sum[4] !== 1) {
			if (own && stub.peeksNand) {
				for (let o = 0; o < BLOCK; o += SHORT_REPLY) {
					if (signal?.aborted) throw stopped();
					const n = Math.min(SHORT_REPLY, BLOCK - o);
					const r = await stub.request(OP.PEEK, concat(be32(a + o), new Uint8Array([n >> 8, n & 0xFF, MEM_SPI])), { timeout: waits.reply, retries: ASKS });
					if (r.length !== n) throw new FrameError(`short read of ${r.length} bytes, wanted ${n}`);
					block.set(r, o);
				}
			} else {
				for await (const { block: b } of stub.streamBlocks(a, 1, MEM_SPI, { lz4: true, reply: waits.reply, gap: own ? waits.gap : 0 })) block.set(b);
			}
		}
		last = block;
		if (crc32(block) !== new DataView(sum.buffer, sum.byteOffset).getUint32(0)) throw new FrameError("the block doesn't match the radio's checksum");
		copy.stats.proven++;
		return block;
	};

	// the radio on the line is the one the copy is of, with the loader set up for its memory. The ID comes first: the
	// board record makes the loader drive the memory chip's pins, which may be other pins on another radio
	const sameRadio = async () => {
		if (copy.uid && !(await stub.uniqueId(copy.uid))) throw Object.assign(new StubError("another radio answers: the backup is of the one it was started with"), { refusal: true, other: true });
		await stub.configure();
		if (stub.info.spiSize !== copy.size) throw Object.assign(new StubError(`the radio's memory now reads as ${stub.info.spiSize / 0x100000} MB, not ${copy.size / 0x100000} MB`), { refusal: true });
	};
	const answers = async () => {
		if (stub.s.lost) return false;
		try {
			await stub.drain(own ? waits.quiet : waits.quietCable);
			await stub.hello({ retries: 1 });
			return true;
		} catch (e) {
			return false;
		}
	};
	const comeBack = async (why) => {
		event(`${hex8(copy.done)}: the radio went away (${why})`);
		onAway(true);
		const until = Date.now() + waits.away;
		for (;;) {
			if (signal?.aborted) throw stopped();
			try {
				await reattach(stub);
				await sameRadio();
				break;
			} catch (e) {
				if (e.refusal || Date.now() >= until) throw e.refusal ? e : Object.assign(new StubError(`the radio stopped answering at ${hex8(copy.done)} and didn't come back (${why}; ${e.message})`), { gone: true });
				await sleep(waits.look);
			}
		}
		copy.stats.reconnects++;
		event(`${hex8(copy.done)}: the radio answers again`);
		onAway(false);
	};

	// sure: blocks still to read as proven. The first always: nothing is known of the line yet
	let sure = 1, hold = 0, since = Infinity, pack = PACK, dirty = true;
	let fails = 0, busy = 0, awayAt = -1, aways = 0;
	let known = false;	// sameRadio: the radio may be another one since the last run
	let reading = false;	// a failure is one of the block at copy.done, not of a question about the radio
	let bad = null;		// the loader's count of failed ECC pages when it was last asked
	const ecc = async () => {
		const n = await stub.badPages(), from = copy.looked;
		if (bad !== null && n !== bad && copy.done - from > BLOCK) {
			// which of these blocks: each read again on its own
			bad = n;
			sure = Math.max(sure, (copy.done - from) / BLOCK);
			copy.rewind();
			return;
		}
		if (bad !== null && n !== bad && copy.done > from) {
			const l = copy.ecc.at(-1);
			if (l?.[1] === from) l[1] = copy.done;
			else {
				copy.ecc.push([from, copy.done]);
				event(`${hex8(from)}: bit errors the chip can't correct, from here`);
			}
		}
		bad = n;
		copy.looked = copy.done;
	};
	const skip = (why) => {
		// the blocks the chip's table lists stay busy or fail on many radios, and their data is elsewhere: not counted
		const listed = new Set(copy.bad);
		const unread = copy.unread.filter((a) => !listed.has(Math.floor(a / ERASE))).length;
		if (unread >= UNREAD_MAX) throw new StubError(`${hex8(copy.done)}: ${why}, as at ${unread} places before it`);
		event(`${hex8(copy.done)}: not read, ${why}`);
		copy.unread.push(copy.done);
		copy.put(last || new Uint8Array(BLOCK).fill(0xFF));
		progress(copy.done, end);
		// listed already: what the tries at it did to the count is no other block's, and a rewind never goes back into it
		copy.looked = copy.done;
		bad = null;
		last = null;
		fails = busy = 0;
	};

	copy.stats.runs++;
	copy.rewind();
	try {
		while (!copy.finished) {
			if (signal?.aborted) throw stopped();
			const at = copy.done, t = Date.now(), one = sure > 0;
			reading = false;
			try {
				if (dirty) {
					await stub.drain(own ? waits.quiet : waits.quietCable);
					if (!known) await sameRadio();
					known = true;
					// the blocks a cut READ saved before it stopped are counted before the next read adds its own
					if (bad === null || copy.done > copy.looked) await ecc();
					dirty = false;
					if (copy.done !== at) continue;	// read again one block at a time, from where they start
				}
				reading = at < end;
				if (!reading) {
					// all saved: only the last look at the count is missing
				} else if (sure > 0) {
					copy.put(await proven(at));
					sure--;
					progress(copy.done, end);
				} else {
					const n = Math.min(pack, (end - at) / BLOCK);
					for await (const { block, wire } of stub.streamBlocks(at, n, MEM_SPI, { lz4: true, reply: waits.reply, gap: own ? waits.gap : 0 })) {
						copy.put(block);
						since += wire > SHORT_REPLY;	// a short reply says nothing about long ones
						fails = 0;
						progress(copy.done, end);
					}
					pack = Math.min(PACK, pack * 2);
				}
				reading = false;
				last = null;
				if (at < end) fails = busy = 0;
				await ecc();
			} catch (e) {
				if (e.status === FLASHERR && reading) {
					sure = Math.max(sure, 1);
					dirty = true;
					if (++busy >= BUSY_TRIES) skip("the memory chip didn't answer");
					continue;
				}
				if (e.refusal || (!isTransport(e) && !stub.s.lost)) throw e;
				dirty = true;
				if (hidden()) copy.stats.hidden++;
				const partly = /short|checksum|match/.test(e.message);
				copy.stats[partly ? "cut" : "late"]++;
				event(`${hex8(copy.done)}: ${e.message}, after ${Date.now() - t} ms, ${!reading ? "a question about the radio" : one ? "one block asked for" : `${Math.min(pack, (end - at) / BLOCK)} blocks asked for`}${hidden() ? ", page in the background" : ""}, ${stub.s.lineErrors || 0} serial errors so far`);
				const moved = copy.done > at;
				if (reading && !one) {
					hold = since < SOON ? Math.min(HOLD_MAX, hold * 2 || 1) : 1;
					since = 0;
					sure = hold;
					// the loader counted the failed pages of every block the READ asked for, not only those it sent: the
					// blocks it sent are read again one at a time, against a new count
					copy.rewind();
					bad = null;
				}
				sure = Math.max(sure, 1);
				pack = 1;
				fails = moved ? 1 : fails + 1;
				if (!stub.s.lost && (fails < 3 || await answers())) {
					if (fails < TRIES) continue;
					if (!reading) throw new StubError(`${hex8(copy.done)}: the radio's ID or its count of failed pages: no clean read after ${fails} tries (${e.message})`);
					skip(e.message);
					continue;
				}
				aways = awayAt === copy.done ? aways + 1 : 1;
				awayAt = copy.done;
				if (aways > AWAY_TRIES) throw new StubError(`the radio stops answering each time at ${hex8(copy.done)} (${e.message})`);
				await comeBack(e.message);
				bad = null;	// the loader may have been started again
				copy.rewind();
				last = null;	// it may be of a block after the one read next
				fails = busy = 0;
				sure = Math.max(sure, 1);
			}
		}
	} finally {
		copy.stats.ms += Date.now() - t0;
	}
	return copy;
}
