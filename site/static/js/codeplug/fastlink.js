// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The fast codeplug protocol (docs/spec/cps-fast.md): the debug link's CODEPLUG command, 4 KB blocks compared by
// CRC-32 and moved as LZ4 streams. transport.js uses it when the radio lists CPS_FAST; the open-firmware CPS stays the
// way for everything else. Addresses are image addresses, as in transport.js: the radio adds its base.

import { LinkError, frame, parseFrames } from "../flasher/link.js";
import { decodeBlock, encodeBlock } from "../flasher/lz4.js";
import { concat, crc32, le32, sleep, u16le, u32le } from "../flasher/bytes.js";
import { note } from "../diag.js";

export const BLOCK = 4096;
const CMD = 0x1C;
const OP = { INFO: 0, SUMS: 1, READ: 2, BEGIN: 3, BLOCK: 4, DATA: 5, END: 6, COMMIT: 7, STATUS: 8, ABORT: 9 };
export { CMD as FAST_CMD, OP as FAST_OP };
const LOOKS = new Set([OP.INFO, OP.SUMS, OP.READ, OP.STATUS]);	// change nothing: a lost answer is asked for again
export const REASON = { RANGE: 1, STORAGE: 2, NO_STAGING: 3, STAGE_FULL: 4, STAGE_BUSY: 5, STATE: 6, CRC: 7, STREAM: 8, FLASH: 9, BASE: 10 };
const WINDOW = 8;		// DATA requests in flight (3.6)
const FORMAT_LZ4 = 1, FORMAT_BLANK = 2, FORMAT_PATCH = 3;
export const BLANK_CRC = 0xF154670A;
const STATE = { OPEN: 1, BLOCK: 2, COMMITTING: 3 };	// STATUS (3.5)
const SESSION_MS = 10000;	// the radio ends a session this long after its last request (3.4)
const SAME_MS = 1500;		// an answer to which radio this is: short, so that a session outlives the question
const inSession = (st) => st.state === STATE.OPEN || st.state === STATE.BLOCK;
// Write sessions this page may have left open: chip UID -> when the last request the radio answered went out
const left = new Map();

export class FastError extends Error {
	constructor(what, status, reason = 0) {
		super(`${what}: status ${status}${reason ? ` reason ${reason}` : ""}`);
		this.name = "FastError";
		Object.assign(this, { what, status, reason });
	}
}

const u16 = (n) => [n & 0xFF, (n >> 8) & 0xFF];
const isBlank = (b) => b.every((x) => x === 0xFF);
const lostAnswer = (e) => e instanceof FastError && e.status === "no answer";

export class FastLink {
	// link: the debug link client (flasher/link.js Link): its stream, sequence counter and wait
	constructor(link) {
		this.link = link;
		this.s = link.s;
		this.wire = 0;		// bytes sent and received, for the log and the tests
		this.requests = 0;
		this.patched = 0;	// blocks sent as patches
		this.encoded = new WeakMap();	// block bytes -> { base, out }: the plan's encode, used again by the write
		this.radio = null;	// { board, uid } of the radio this link was made for (settle)
		this.sent = 0;		// when the last request that was answered went out
	}

	// Whether the radio on the line is still this.radio, by its board and chip UID. False too when it doesn't answer or
	// has no UID to tell it by
	async same() {
		if (!this.radio?.uid) return false;
		const { link } = this, timeout = link.timeout;
		link.timeout = Math.min(timeout, SAME_MS);
		try {
			for (let n = 0; n < 3; n++) {
				try {
					return (await link.version()).board === this.radio.board && (await link.chip())?.uid === this.radio.uid;
				} catch (e) {
					if (!(e instanceof LinkError)) throw e;
				}
			}
			return false;
		} finally {
			link.timeout = timeout;
		}
	}

	// Before anything else on a new connection to radio: a write cut off earlier may have left its session open or its
	// commit running (3.8). A session is ended only when this page opened it. Any other may be another host's work:
	// nothing is sent for as long as the radio keeps an abandoned one. waiting() is called when this takes more than a
	// moment, and what it returns once it is over. False when the commit didn't end in its time: the codeplug isn't whole
	async settle(radio, waiting = () => () => {}) {
		this.radio = radio;
		let over = null, st = null;
		const mine = Date.now() - (left.get(radio.uid) ?? -Infinity) < SESSION_MS;
		try {
			st = await this.status();
			if (inSession(st) && mine) {
				await this.abort();
				st = await this.status();
			}
			if (inSession(st)) {
				note("a write session is open on the radio: waiting for its end");
				over = waiting();
				await sleep(SESSION_MS + 500);
				st = await this.status();
			}
			if (!inSession(st)) left.delete(radio.uid);	// ours is over: the next one is another host's
			const until = Date.now() + 5000 + st.blocks * 2000;
			while (st.state === STATE.COMMITTING && Date.now() < until) {
				over ??= waiting();
				await sleep(100);
				st = await this.status();
			}
		} catch (e) {
			if (!(e instanceof FastError)) throw e;
			note("the radio's write session is unknown", { error: e.message });
		} finally {
			over?.();
		}
		return st?.state !== STATE.COMMITTING;
	}

	next() {
		this.link.seq = (this.link.seq + 1) & 0xFF;
		return this.link.seq;
	}

	// Answers to the frames sent with seqs, in order: [{status, reason, data}], undefined for one that didn't come
	async answers(seqs, timeout) {
		const got = await this.link.waitFor((buf) => {
			const fs = parseFrames(buf);
			const all = seqs.map((q) => fs.find((f) => f.seq === q && (f.cmd === (CMD | 0x80) || f.cmd === 0xFF)));
			if (all.every(Boolean)) return all;
			return undefined;
		}, timeout);
		const fs = got || parseFrames(this.s.buf);
		const out = seqs.map((q) => fs.find((f) => f.seq === q && (f.cmd === (CMD | 0x80) || f.cmd === 0xFF)));
		const end = out.reduce((n, f) => Math.max(n, f?.end || 0), 0);
		if (end) this.s.take(end);
		for (const f of out) if (f) this.wire += f.payload.length + 8;
		return out.map((f) => f && { status: f.payload[0], reason: f.payload[0] === 7 ? f.payload[1] || 0 : 0, data: f.payload.subarray(1) });
	}

	// One request and its answer; throws FastError unless the status is OK. Busy (the storage sector buffer taken, a
	// commit running) is waited out for a few seconds
	async op(what, payload, { timeout } = {}) {
		const until = Date.now() + 5000;
		for (let lost = 0; ;) {
			this.s.clear();
			const seq = this.next();
			const f = frame(CMD, seq, Uint8Array.from(payload));
			this.wire += f.length;
			this.requests++;
			const at = Date.now();
			await this.s.write(f);
			const [r] = await this.answers([seq], timeout);
			if (r) this.sent = at;
			// a radio that went away while it was asked (unplugged, restarted) is a lost connection, as a write to it
			// would say (link.js SerialStream.write), not a radio that won't answer
			if (!r && this.s.lost) throw new DOMException("The device has been lost.", "NetworkError");
			if (!r && LOOKS.has(payload[0]) && lost++ < 1) continue;
			if (!r) throw new FastError(what, "no answer");
			if (r.status === 3 && Date.now() < until) {
				await sleep(20);
				continue;
			}
			if (r.status !== 0) throw new FastError(what, r.status, r.reason);
			return r.data;
		}
	}

	// INFO (3.1), or null from a radio that doesn't speak the protocol
	async info() {
		let d;
		try {
			d = await this.op("info", [OP.INFO]);
		} catch (e) {
			if (e instanceof FastError) return null;
			throw e;
		}
		if (d.length < 26 || d[0] !== 1) return null;
		this.limits = {
			version: d[0], staging: !!(d[1] & 1), writable: !!(d[1] & 2), patch: !!(d[1] & 4), block: u16le(d, 2), sums: d[4], data: d[5],
			read: u16le(d, 6), eeSize: u32le(d, 8), flashStart: u32le(d, 12), end: u32le(d, 16), base: u32le(d, 20),
			stageMax: u16le(d, 24),
		};
		return this.limits;
	}

	// The CRC and blank flag of each block from addr: [{addr, crc, blank}]
	async sums(addr, count) {
		const out = [];
		for (let i = 0; i < count;) {
			const n = Math.min(this.limits.sums, count - i), a = addr + i * BLOCK;
			const d = await this.op("sums", [OP.SUMS, ...le32(a), n]);
			const mask = u16le(d, 5);
			for (let k = 0; k < n; k++) out.push({ addr: a + k * BLOCK, crc: u32le(d, 7 + 4 * k), blank: !!(mask & (1 << k)) });
			i += n;
		}
		return out;
	}

	// One block's 4096 bytes. A block that changes while it is read (its length or CRC moves) is read again
	async read(addr) {
		for (let tries = 0; tries < 3; tries++) {
			let stream = new Uint8Array(0), len = -1, crc = 0, changed = false;
			while (len < 0 || stream.length < len) {
				const d = await this.op("read", [OP.READ, ...le32(addr), ...u16(stream.length)]);
				if (d[4] === FORMAT_BLANK) return new Uint8Array(BLOCK).fill(0xFF);
				const l = u16le(d, 5), c = u32le(d, 7);
				if (len >= 0 && (l !== len || c !== crc)) {
					changed = true;
					break;
				}
				len = l;
				crc = c;
				stream = concat(stream, d.subarray(14));	// after the offset, a reserved byte (3.3)
			}
			if (changed) continue;
			const out = decodeBlock(stream, BLOCK);
			if (crc32(out) === crc) return out;
		}
		throw new FastError("read", "changing", 0);
	}

	// A lost answer may mean the session opened, and a second BEGIN would be refused: end it and open it again. Not on
	// another radio, swapped in since: the write planned for the first one would go to it
	async begin(staged) {
		let d;
		try {
			d = await this.op("begin", [OP.BEGIN, staged ? 1 : 0]);
		} catch (e) {
			if (!lostAnswer(e)) throw e;
			if (!(await this.abort())) throw e;
			note("fast write: BEGIN answer lost, session ended and opened again");
			d = await this.op("begin", [OP.BEGIN, staged ? 1 : 0]);
		}
		return u16le(d, 0);
	}

	// The stream a block goes as: a patch of base (the radio's bytes of the block now) when the radio takes them and
	// it's shorter, else plain. {format, stream}
	encode(bytes, base) {
		const hit = this.encoded.get(bytes);
		if (hit && hit.base === base) return hit.out;
		const plain = encodeBlock(bytes);
		let out = { format: FORMAT_LZ4, stream: plain };
		if (base && this.limits?.patch) {
			const patch = encodeBlock(bytes, base);
			if (patch.length < plain.length) out = { format: FORMAT_PATCH, stream: patch, plain };
		}
		this.encoded.set(bytes, { base, out });
		return out;
	}

	// One block: BLOCK, its stream in DATA windows of 8, then END. A window that goes wrong sends the block again,
	// one DATA at a time (3.6), and so does a lost BLOCK or END answer (3.4). base: the radio's bytes of the block as
	// the host last saw them (CRC checked against SUMS), for a patch; a radio whose block turns out to be another
	// refuses it and gets the plain stream
	async write(addr, bytes, base = null) {
		const crc = crc32(bytes);
		const blank = isBlank(bytes);
		const enc = blank ? null : this.encode(bytes, base);
		let format = blank ? FORMAT_BLANK : enc.format, stream = blank ? new Uint8Array(0) : enc.stream;
		for (let window = WINDOW, lost = 0; ;) {
			const head = [OP.BLOCK, ...le32(addr), format, ...u16(stream.length), ...le32(crc)];
			try {
				await this.op("block", format === FORMAT_PATCH ? [...head, ...le32(crc32(base))] : head);
				if (!blank && !(await this.data(stream, window))) {
					if (window === 1) throw new FastError("data", "refused", REASON.STREAM);
					note("fast write: window failed, block sent again one DATA at a time", { addr });
					window = 1;
					continue;
				}
				// END writes the flash: a sector erase can take 400 ms, two of them in direct mode
				await this.op("end", [OP.END], { timeout: 5000 });
			} catch (e) {
				// END after a lost answer is refused: the block is sent again. A patch whose block the lost END
				// wrote no longer matches its base, and BASE sends it whole
				if (lostAnswer(e) && lost++ < 2) {
					note(`fast write: ${e.what.toUpperCase()} answer lost, block sent again`, { addr });
					continue;
				}
				// BASE at BLOCK, or at END when the block changed while the patch decoded (the VFO moved)
				if (!(e instanceof FastError && e.reason === REASON.BASE && format === FORMAT_PATCH)) throw e;
				note("fast write: the radio's block isn't the one the patch was made against, sent whole", { addr });
				format = FORMAT_LZ4;
				stream = enc.plain || encodeBlock(bytes);
				continue;
			}
			break;
		}
		if (format === FORMAT_PATCH) this.patched++;
		return stream.length;
	}

	// The stream's DATA requests, window at a time; false when an answer is missing or refused
	async data(stream, window) {
		const per = this.limits.data;
		for (let off = 0; off < stream.length;) {
			const seqs = [], frames = [];
			for (let k = 0; k < window && off < stream.length; k++) {
				const n = Math.min(per, stream.length - off), seq = this.next();
				frames.push(frame(CMD, seq, Uint8Array.from([OP.DATA, ...u16(off), ...stream.subarray(off, off + n)])));
				seqs.push(seq);
				off += n;
			}
			this.s.clear();
			const all = concat(...frames);
			this.wire += all.length;
			this.requests += frames.length;
			const at = Date.now();
			await this.s.write(all);
			const got = await this.answers(seqs);
			if (got.some(Boolean)) this.sent = at;
			if (got.some((r) => !r || r.status !== 0)) return false;
		}
		return true;
	}

	// A lost answer: STATUS tells whether the COMMIT came (committing, done or failed) or the session still waits for it
	async commit() {
		for (let lost = 0; ;) {
			try {
				await this.op("commit", [OP.COMMIT], { timeout: 5000 });
				return;
			} catch (e) {
				if (!lostAnswer(e) || lost++ >= 2) throw e;
			}
			const st = await this.status();
			if (st.state === 3 || st.state === 4) return;
			if (st.state === 5) throw new FastError("commit", 7, st.reason);
			if (st.state !== 1) throw new FastError("commit", "no answer");
			note("fast write: COMMIT answer lost before it came, sent again");
		}
	}

	async status() {
		const d = await this.op("status", [OP.STATUS]);
		return { state: d[0], mode: d[1], blocks: u16le(d, 2), copied: u16le(d, 4), reason: d[6] };
	}

	// End the session this link opened. Only on a radio that is still the same one: after a swap, a session there is
	// someone else's. One that may still be open is kept in mind for the next connection (settle). False when the radio
	// is gone, is another one or has no chip UID to tell it by
	async abort() {
		const uid = this.radio?.uid, at = this.sent;
		let same = false;
		try {
			same = await this.same();
			if (!same) throw new FastError("abort", "not the same radio");
			await this.op("abort", [OP.ABORT]);
			left.delete(uid);
		} catch {
			// the radio gone, or a commit running: a session left open times out by itself
			if (uid) left.set(uid, at);
		}
		return same;
	}
}
