// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// How the codeplug editor reaches a radio. A transport reads the codeplug's regions into an image and writes back
// the bytes that changed; the page doesn't care how. Today there is one, "cps-serial", over the radio's USB serial port
// or the programming cable. It speaks the fast codeplug protocol (docs/spec/cps-fast.md, fastlink.js: 4 KB blocks
// compared by CRC-32, LZ4 on the wire) when the radio lists CPS_FAST, and the radio's open-firmware CPS
// (docs/spec/cps-protocol.md 2) otherwise or for a block the fast protocol refuses.
//
// Addresses here are image addresses (image.js); a transport adds the radio's base (its flash map's openfw_eeprom:
// 0x700000 on the DM-32UV) on the wire. Writes send only changed bytes inside the codeplug's regions, never whole
// sectors: a sector the codeplug shares with the radio's own settings (0x6000) keeps them.

import { CodeplugImage, EDITOR_REGIONS, IDDB_HEADER, CODEPLUG_SPAN } from "./image.js";
import { readHeader, extent, AREA1, AREA1_SIZE, AREA2 } from "./iddb.js";
import { GENERAL, BOOT_TEXT, decodeGeneral } from "./records.js";
import { KV_ADDR, KV_SIZE } from "./kv.js";
import { keepUnitIds } from "./channelmodes.js";
import { Link, probe, whyNoAnswer } from "../flasher/link.js";
import { crc32, sleep } from "../flasher/bytes.js";
import { FastLink, FastError, BLOCK, REASON } from "./fastlink.js";
import { note } from "../diag.js";

export class TransportError extends Error {
	constructor(code, params = {}) {
		super(code);
		this.name = "TransportError";
		this.code = code;
		this.params = params;
	}
}

// The radio's settings block starts inside the first region (open-firmware-cps.md 7.1): never written
const KEEP_OUT = [[0x604B, 0x6060]];
// The VFO pair: a read shows the radio's live VFOs there, not the bytes written (open-firmware-cps.md 2.2, "VFO
// overlay"), so a verify doesn't compare it
export const VFOS = [0x7590, 0x7600];

// What makes one radio itself (open-firmware-cps.md 7.3.2, 7.2): its name and DMR ID, and its boot text's two lines.
// Its radio-wide P25 and NXDN unit IDs are records of the settings area (keepUnitIds). A write that
// keeps them programs one codeplug into many radios
export const IDENTITY = [[GENERAL, GENERAL + 8], [GENERAL + 8, GENERAL + 12], [BOOT_TEXT, BOOT_TEXT + 16], [BOOT_TEXT + 16, BOOT_TEXT + 32]];
const IDENTITY_FIELDS = ["radioName", "dmrId", "bootLine1", "bootLine2"];	// what they hold, in the same order

// want with the radio's own identity bytes (own: its bytes as read) in place of the file's. base: the image want was
// opened from; a field edited since is the user's and stays. held: what earlier writes put on this radio; a field with a
// value it had then stays too, as after a redo. units false: the unit IDs stay the file's (no room for the radio's in the
// file's settings area: keepUnitIds throws a RangeError)
export function keepIdentity(want, own, { base = null, held = [], units = true } = {}) {
	const out = want.clone();
	const edited = (a, b) => base && want.bytes.subarray(a, b).some((x, i) => x !== base.bytes[a + i]);
	const now = decodeGeneral(want.bytes), had = held.map((x) => decodeGeneral(x.bytes));	// the same name can be padded two ways
	for (const [i, [a, b]] of IDENTITY.entries()) {
		if (edited(a, b) || had.some((x) => x[IDENTITY_FIELDS[i]] === now[IDENTITY_FIELDS[i]])) continue;
		out.ensure(b);
		out.bytes.set(own.bytes.subarray(a, b), a);
	}
	if (units) keepUnitIds(out.bytes, own.bytes, base?.bytes, held.map((x) => x.bytes));
	return out;
}

// keepIdentity for a write: {kept, unitsFull}. No room in the file's settings area for the radio's unit IDs: the rest of
// its identity is still kept (unitsFull true), so the choice stays offered
export function keepFor(want, own, base = null, held = []) {
	try {
		return { kept: keepIdentity(want, own, { base, held }), unitsFull: false };
	} catch (e) {
		if (!(e instanceof RangeError)) throw e;
		return { kept: keepIdentity(want, own, { base, held, units: false }), unitsFull: true };
	}
}

// What keepIdentity reads of an image: its identity and the settings area that holds the unit IDs
const IDENTITY_AREAS = [...IDENTITY, [KV_ADDR, KV_ADDR + KV_SIZE]];

// Whether keepIdentity changed anything: kept is its result for file
export const identityDiffers = (file, kept) => IDENTITY_AREAS.some(([a, b]) =>
	kept.bytes.subarray(a, b).some((x, i) => x !== file.bytes[a + i]));

// As much of an image as keepIdentity reads, for its held
export const identityOnly = (img) => ({ bytes: img.bytes.slice(0, KV_ADDR + KV_SIZE) });

// A keepIdentity base, kept with a draft so a restored draft still knows what the user edited: identityBytes(base),
// then withIdentity(image, saved) for the base again (anything else saved: image as it is)
export const identityBytes = (img) => IDENTITY_AREAS.map(([a, b]) => img.bytes.slice(a, b));
export function withIdentity(img, saved) {
	if (!Array.isArray(saved) || saved.length !== IDENTITY_AREAS.length || saved.some((x, i) => !(x instanceof Uint8Array)
		|| x.length !== IDENTITY_AREAS[i][1] - IDENTITY_AREAS[i][0])) return img;
	const out = img.clone();
	IDENTITY_AREAS.forEach(([a, b], i) => {
		out.ensure(b);
		out.bytes.set(saved[i], a);
	});
	return out;
}

// Regions of the codeplug a write may change
export function writeRanges() {
	const out = [];
	for (const [a, b] of EDITOR_REGIONS) {
		let s = a;
		for (const [ka, kb] of KEEP_OUT) {
			if (ka >= s && ka < b) {
				if (ka > s) out.push([s, ka]);
				s = Math.max(s, kb);
			}
		}
		if (s < b) out.push([s, b]);
	}
	return out;
}

// The ID database's bytes in an image: the header and records in area 1, the rest in area 2
export function iddbRanges(image) {
	const top = idDbEnd(image.bytes);
	const out = [[AREA1, Math.min(AREA1 + AREA1_SIZE, top)]];
	if (top > AREA2) out.push([AREA2, top]);
	return out;
}

// image with the ID database's areas as the radio has them (radio: its image): after a write that sent no database
export function radioDb(image, radio) {
	image.ensure(radio.bytes.length);
	for (const [a, b] of [[AREA1, AREA1 + AREA1_SIZE], [AREA2, image.bytes.length]]) {
		image.bytes.fill(0xFF, a, b);
		image.bytes.set(radio.bytes.subarray(a, b), a);
	}
	return image;
}

export function idDbEnd(b) {
	return extent(b) || IDDB_HEADER[1];
}

// The 4 KB blocks ranges touch, each with the parts of the ranges inside it: [[addr, [[a, b]]]]
export function blocksOf(ranges) {
	const out = new Map();
	for (const [a, b] of ranges) {
		for (let s = Math.floor(a / BLOCK) * BLOCK; s < b; s += BLOCK) {
			if (!out.has(s)) out.set(s, []);
			out.get(s).push([Math.max(a, s), Math.min(b, s + BLOCK)]);
		}
	}
	return [...out.entries()].sort((x, y) => x[0] - y[0]);
}

const covers = (addr, parts) => parts.reduce((n, [a, b]) => n + b - a, 0) === BLOCK;

// Changed bytes of want against have within ranges, as runs grouped by 4 KB sector: [[sector, [[addr, bytes]]]].
// Runs closer than gap bytes are merged (one request costs more than a few unchanged bytes)
export function changes(want, have, ranges, gap = 16) {
	const sectors = new Map();
	for (const [a, b] of ranges) {
		let i = a;
		while (i < b) {
			if (want[i] === have?.[i] && have) {
				i++;
				continue;
			}
			let j = i + 1, same = 0;
			const sectorEnd = (Math.floor(i / 4096) + 1) * 4096;
			while (j < b && j < sectorEnd && same < gap) {
				same = have && want[j] === have[j] ? same + 1 : 0;
				j++;
			}
			const end = j - same;
			const s = Math.floor(i / 4096) * 4096;
			if (!sectors.has(s)) sectors.set(s, []);
			sectors.get(s).push([i, want.subarray(i, end)]);
			i = end;
		}
	}
	return [...sectors.entries()].sort((x, y) => x[0] - y[0]);
}

// --- Over the radio's codeplug interface ---

export class CpsSerial {
	// stream: a SerialStream (or a simulated one); cable: a programming cable at 115200 baud, where a 32 KB read
	// takes about 3 s
	constructor(stream, { cable = false } = {}) {
		this.id = "cps-serial";
		this.stream = stream;
		this.cable = cable;
		this.link = new Link(stream, { timeout: cable ? 8000 : 2000 });
		this.chunk = cable ? 4096 : 32768;
		this.radio = null;
		this.base = 0;
		this.fast = null;	// the fast protocol's INFO, when the radio speaks it
		this.flash = null;	// the radio's memory chip in bytes, from its radio info (null: it didn't say)
		this.compact = false;	// the radio reads a format C ID database (iddb-compact.md)
		this.aprsCps = false;	// it reads APRS records in the CPS's form (open-firmware-cps.md 7.3.8)
		this.moved = 0;		// bytes the reads took from the radio (not blank or cached blocks): its read rate
	}

	// Which radio answers, matched by the board name it reports to radios.json's codeplug.names. No answer is told
	// apart by what the port gave (link.js whyNoAnswer()): another open firmware that gives its radio info, or bytes
	// that aren't the debug link (another firmware). A radio without a settings region (a memory chip too small for its
	// board's flash map) stores no codeplug and refuses every write: it is no_storage, before anything is read
	async identify(radios) {
		const p = await probe(this.link);
		if (!p) {
			const why = { ...(await whyNoAnswer(this.link)), cable: this.cable };
			note("no answer", why);
			throw new TransportError(why.kind === "openfw" ? "openfw" : why.kind === "other" ? "not_rfoundry"
				: this.cable ? "no_answer_cable" : "no_answer", why);
		}
		const radio = radios.find((r) => r.codeplug?.names?.some((n) => n.toLowerCase() === String(p.board || "").toLowerCase()));
		if (!radio) throw new TransportError("unknown_radio", { board: p.board || "?" });
		this.radio = radio;
		this.base = radio.codeplug.base;
		this.probe = p;
		const features = String(p.features || "").split(",");
		this.compact = features.includes("IDDB_COMPACT");
		this.aprsCps = features.includes("APRS_CPS");
		this.fast = null;
		this.fastLost = false;
		if (features.includes("CPS_FAST") && !this.noFast) {
			const fl = new FastLink(this.link);
			const info = await fl.info().catch(() => null);
			if (info?.writable !== undefined && info.block === BLOCK) {
				this.fl = fl;
				this.fast = info;
			}
		}
		this.flash = await this.link.flashSize();
		note("transport", { fast: !!this.fast, compact: this.compact, staging: this.fast?.stageMax || 0, flash: this.flash });
		if ((await this.storage())?.region === "nomap") throw new TransportError("no_storage", { flash: this.flash });
		return { radio, probe: p };
	}

	// Which radio is on the line now: the board again (identify) and the chip UID, null when the radio doesn't say.
	// A programming cable stays open while the radio on it is swapped, so a write can't trust what an earlier read saw
	async who(radios) {
		await this.identify(radios);
		try {
			return (await this.link.chip())?.uid ?? null;
		} catch {
			return null;
		}
	}

	// The end of the codeplug's room as an image address: the board's (radios.json), or less where the radio says so,
	// by the fast protocol's image end or a memory chip smaller than the board's usual one
	get end() {
		const cp = this.radio?.codeplug;
		if (!cp) return CODEPLUG_SPAN;
		return Math.min(cp.end - cp.base, this.fast?.end || Infinity, this.flash ? this.flash - cp.base : Infinity);
	}

	// The codeplug's regions read into a fresh image (the rest erased); with iddb, the whole ID database too. cache: an
	// image read before; with the fast protocol its blocks whose CRC still matches aren't read again
	async read({ iddb = true, progress = () => {}, signal, cache = null } = {}) {
		return this.fastOr(() => this.fastRead({ iddb, progress, signal, cache }), () => this.cpsRead({ iddb, progress, signal }));
	}

	// The ID database's records into img, a read() without iddb (it holds the header): iddbBytes(img) bytes
	async readIddb(img, { progress = () => {}, signal, cache = null } = {}) {
		if (!readHeader(img.bytes)) return img;
		return this.fastOr(() => this.fastReadIddb(img, { progress, signal, cache }), () => this.cpsReadIddb(img, { progress, signal }));
	}

	// What readIddb() reads, in bytes (0 without a database)
	iddbBytes(img) {
		return readHeader(img.bytes) ? this.iddbRest(img).reduce((n, [a, b]) => n + b - a, 0) : 0;
	}

	// The database's ranges after its header, cut at the end of the radio's flash
	iddbRest(img) {
		return iddbRanges(img).map(([a, b]) => [Math.max(a, IDDB_HEADER[1]), Math.min(b, this.end)]).filter(([a, b]) => b > a);
	}

	// The database's header first, so the progress covers the whole read, database too
	async cpsRead({ iddb, progress, signal }) {
		const img = await this.cpsGet(CodeplugImage.from(new Uint8Array(0)), [IDDB_HEADER], { signal });
		return this.cpsGet(img, [...EDITOR_REGIONS, ...(iddb ? this.iddbRest(img) : [])], { signal, progress });
	}

	cpsReadIddb(img, { progress, signal }) {
		return this.cpsGet(img, this.iddbRest(img), { progress, signal });
	}

	async cpsGet(img, ranges, { signal, progress = () => {} }) {
		const total = ranges.reduce((n, [a, b]) => n + b - a, 0);
		let done = 0;
		for (const [a, b] of ranges) {
			const r = await this.link.cpsDump(1, this.base + a, b - a, {
				chunk: this.chunk, signal, progress: (n) => progress(done + n, total),
			});
			if (!r.complete) throw new TransportError("read_refused", { addr: a });
			img.ensure(b);
			img.bytes.set(r.data, a);
			done += b - a;
			this.moved += b - a;
		}
		return img;
	}

	// The ID database's header alone (iddbBytes() then says what reading the rest takes)
	async readIddbHeader({ signal } = {}) {
		const img = CodeplugImage.from(new Uint8Array(0));
		return this.fastOr(() => this.fastBlocks(img, [IDDB_HEADER], { signal }).then(() => img), () => this.cpsGet(img, [IDDB_HEADER], { signal }));
	}

	// What a write sends. Fast: the blocks whose CRC on the radio differs from want's (have: the radio's bytes as last
	// read, trusted for a block only where its CRC matches). CPS: the codeplug's bytes that differ from have (null:
	// everything), and with iddb the whole ID database (never read back first: it can be megabytes). cache (fast
	// only): an older image of this radio (kept in the browser), also trusted per block by CRC: a block found in have
	// or cache goes as a patch of it
	async plan(want, have, { iddb = false, cache = null } = {}) {
		return this.fastOr(() => this.fastPlan(want, have, { iddb, cache }), () => this.cpsPlan(want, have, { iddb }));
	}

	// fast() with the fast protocol, else cps(); cps() too when the radio refuses a block as out of range. SUMS, READ and
	// BLOCK share that check, so a read or a plan meets it before anything is written. A read whose answers don't come
	// (a port that cuts long replies) is done by the CPS, and so is every later read or write; never a write cut short
	async fastOr(fast, cps, { write = false } = {}) {
		if (this.fast && !this.fastLost) {
			try {
				return await fast();
			} catch (e) {
				const lost = !write && e instanceof FastError && e.status === "no answer";
				if (!(e instanceof FastError && e.reason === REASON.RANGE) && !lost) throw e;
				this.fastLost ||= lost;
				note(lost ? "fast protocol read unanswered: the CPS takes over" : "fast protocol refused a block: the CPS takes over", { error: e.message });
			}
		}
		return cps();
	}

	cpsPlan(want, have, { iddb = false } = {}) {
		const plan = changes(want.bytes, have?.bytes ?? null, writeRanges());
		if (iddb) plan.push(...changes(want.bytes, null, iddbRanges(want)));
		plan.sort((x, y) => x[0] - y[0]);
		const bytes = plan.reduce((n, [, runs]) => n + runs.reduce((m, [, d]) => m + d.length, 0), 0);
		return { plan, bytes };
	}

	// The radio's settings region (debuglink.md 3.13): {region: "ours" | "foreign" | "none", ...}, or null when the
	// radio doesn't say. A foreign region (another firmware's data still there) makes the radio refuse every write
	async storage() {
		try {
			return await this.link.storageInfo();
		} catch {
			return null;
		}
	}

	// Erase a foreign region, or a foreign ID database range, and take it; true once the radio reports it ours. A range
	// claimed moves the image's end: the fast protocol's INFO is read again
	async claimStorage() {
		const done = await this.link.storageClaim();
		if (done && this.fl) this.fast = await this.fl.info().catch(() => this.fast);
		return done;
	}

	// One sector, tried twice: a sector left pending by an interrupted session is refused once and then dropped, and a
	// reply lost on the way is worth one more try (the sector is rewritten whole from the radio's copy, so a repeat is
	// harmless)
	async writeSector(sector, runs) {
		const parts = runs.map(([a, d]) => [this.base + a, d]);
		if (await this.link.cpsWriteParts(this.base + sector, parts)) return;
		const first = this.link.writeFailure;
		note("sector write failed, trying again", { sector, ...first });
		await sleep(first?.result === "no answer" ? 1500 : 200);
		this.stream.clear?.();
		if (await this.link.cpsWriteParts(this.base + sector, parts)) return;
		const fail = this.link.writeFailure || first || {};
		if (fail.result === "no answer") throw new TransportError("write_no_answer", { addr: sector, step: fail.what });
		const st = await this.storage();
		if (st?.region === "foreign") throw new TransportError("storage_foreign", { addr: sector });
		throw new TransportError("write_refused", { addr: sector, step: fail.what });
	}

	// Write the plan; throws when the radio refuses a sector
	async write(want, have, { iddb = false, progress = () => {}, signal, cache = null } = {}) {
		if (iddb && idDbEnd(want.bytes) > this.end) throw new TransportError("iddb_too_big");
		return this.fastOr(() => this.fastWrite(want, have, { iddb, progress, signal, cache }), () => this.cpsWrite(want, have, { iddb, progress, signal }), { write: true });
	}

	async cpsWrite(want, have, { iddb, progress, signal }) {
		const { plan, bytes: total } = this.cpsPlan(want, have, { iddb });
		// the ID database's header erased before the rest of it and its sector written last (iddb-compact.md 4.3), so a
		// write cut short leaves no database rather than a new header over old records
		let order = plan;
		const head = iddb ? plan.find(([s]) => s === AREA1) : null;
		if (head) {
			await this.writeSector(AREA1, [[AREA1, new Uint8Array(IDDB_HEADER[1] - AREA1).fill(0xFF)]]);
			order = [...plan.filter((p) => p !== head), head];
		}
		let done = 0;
		for (const [sector, runs] of order) {
			if (signal?.aborted) throw new TransportError("stopped");
			await this.writeSector(sector, runs);
			done += runs.reduce((m, [, d]) => m + d.length, 0);
			progress(done, total);
		}
		return { bytes: total, sectors: plan.length, plan };
	}

	// Read back what a write changed: the fast protocol's blocks by their CRC, the CPS's runs byte by byte
	async verify(want, plan, { progress = () => {} } = {}) {
		if (plan.fast) return this.fastVerify(plan, { progress });
		let done = 0;
		for (const [, runs] of plan) {
			for (const [a, d] of runs) {
				const r = await this.link.cpsDump(1, this.base + a, d.length, { chunk: this.chunk });
				const bad = r.data.findIndex((x, i) => x !== d[i] && !(a + i >= VFOS[0] && a + i < VFOS[1]));
				if (bad >= 0) throw new TransportError("verify_failed", { addr: a + bad });
				// a read the radio refused part way is no mismatch: say where the read-back stopped
				if (!r.complete) throw new TransportError("verify_incomplete", { addr: a + r.data.length });
			}
			progress(++done, plan.length);
		}
	}

	// --- The fast protocol (cps-fast.md) ---

	// The blocks of ranges into img: blank ones filled, ones whose CRC matches cache copied from it, the rest read
	async fastBlocks(img, ranges, { cache, progress = () => {}, signal, done = 0, total = 0 }) {
		const blocks = blocksOf(ranges);
		const sums = await this.fastSums(blocks.map(([a]) => a));
		for (const [a] of blocks) {
			if (signal?.aborted) throw new TransportError("stopped");
			const s = sums.get(a);
			img.ensure(a + BLOCK);
			const c = cache?.bytes.length >= a + BLOCK ? cache.bytes.subarray(a, a + BLOCK) : null;
			if (s.blank) img.bytes.fill(0xFF, a, a + BLOCK);
			else if (c && crc32(c) === s.crc) img.bytes.set(c, a);
			else {
				img.bytes.set(await this.fl.read(a), a);
				this.moved += BLOCK;
			}
			progress(done += BLOCK, total);
		}
		return done;
	}

	// SUMS of the blocks at addrs: a Map addr -> {crc, blank}, in runs of consecutive blocks
	async fastSums(addrs) {
		const out = new Map();
		for (let i = 0; i < addrs.length;) {
			let n = 1;
			while (i + n < addrs.length && addrs[i + n] === addrs[i] + n * BLOCK) n++;
			for (const s of await this.fl.sums(addrs[i], n)) out.set(s.addr, s);
			i += n;
		}
		return out;
	}

	// Whole blocks, so the image also holds the radio's bytes around the ranges (the records after the ID database
	// header): a later read or write matches a block's CRC against it. Nothing writes them back
	async fastRead({ iddb, progress, signal, cache }) {
		const img = CodeplugImage.from(new Uint8Array(0));
		await this.fastBlocks(img, [IDDB_HEADER], { cache, signal });
		return this.fastReadIddb(img, { cache, progress, signal, regions: true, iddb });
	}

	// Whole blocks of the database after its header's block (read whole with the header), and with regions the
	// codeplug's too, in one pass
	async fastReadIddb(img, { cache, progress, signal, regions = false, iddb = true }) {
		const ranges = blocksOf([...(regions ? EDITOR_REGIONS : []), ...(iddb ? this.iddbRest(img) : [])])
			.filter(([a]) => a < IDDB_HEADER[0] || a >= IDDB_HEADER[0] + BLOCK).map(([a]) => [a, a + BLOCK]);
		await this.fastBlocks(img, ranges, { cache, progress, signal, total: ranges.length * BLOCK });
		return img;
	}

	// [[addr, bytes, base]] for every block of ranges whose bytes on the radio differ from want's within the ranges:
	// the radio's own bytes stay outside them (KEEP_OUT, a sector's other contents). A block the ranges fill isn't
	// read. base: the radio's bytes of the block when known (blank, have's or cache's with the radio's CRC, or read),
	// for a patch
	async fastChanged(want, have, ranges, sums, cache = null) {
		const out = [];
		for (const [a, parts] of blocksOf(ranges)) {
			const s = sums.get(a);
			let base = s.blank ? new Uint8Array(BLOCK).fill(0xFF) : known(have, a, s.crc) || known(cache, a, s.crc);
			if (!base && !covers(a, parts)) base = await this.fl.read(a);
			const next = covers(a, parts) ? new Uint8Array(BLOCK).fill(0xFF) : base.slice();
			for (const [x, y] of parts) next.set(want.bytes.subarray(x, y), x - a);
			if (crc32(next) !== s.crc) out.push([a, next, base]);
		}
		return out;
	}

	async fastPlan(want, have, { iddb = false, cache = null } = {}) {
		const cp = writeRanges(), db = iddb ? iddbRanges(want) : [];
		want.ensure(Math.max(...[...cp, ...db].map(([, b]) => b)));
		const sums = await this.fastSums(blocksOf([...cp, ...db]).map(([a]) => a));
		const codeplug = await this.fastChanged(want, have, cp, sums, cache);
		const ids = iddb ? await this.fastChanged(want, have, db, sums, cache) : [];
		// the database's header block: rewritten first erased and again last whenever any of it changes (iddb-compact.md
		// 4.3), so a write cut short leaves no database rather than a mix
		if (ids.length && !ids.some(([a]) => a === AREA1)) {
			const s = sums.get(AREA1);
			const base = s.blank ? new Uint8Array(BLOCK).fill(0xFF) : known(have, AREA1, s.crc) || known(cache, AREA1, s.crc);
			ids.unshift([AREA1, want.bytes.slice(AREA1, AREA1 + BLOCK), base]);
		}
		const plan = [...codeplug, ...ids];
		plan.fast = true;
		plan.codeplug = codeplug.length;
		const bytes = plan.reduce((n, [, b, base]) => n + (b.every((x) => x === 0xFF) ? 0 : this.fl.encode(b, base).stream.length), 0);
		return { plan, bytes, blocks: plan.length };
	}

	async fastWrite(want, have, { iddb, progress, signal, cache }) {
		const { plan, bytes } = await this.fastPlan(want, have, { iddb, cache });
		const codeplug = plan.slice(0, plan.codeplug), ids = plan.slice(plan.codeplug);
		let done = 0;
		const total = plan.length + (ids.length ? 1 : 0);	// the header block goes twice
		const step = () => progress(++done, total);
		const refused = [];
		if (codeplug.length) {
			const staged = this.fast.staging && codeplug.length <= this.fast.stageMax;
			await this.fastSession(staged, codeplug, { signal, step, refused });
		}
		if (ids.length) {
			// header block first with the header erased, the rest, then the header block as it should be
			// each a patch of what the radio holds then: the header block's second write of its first
			const head = ids.find(([a]) => a === AREA1), first = head[1].slice();
			first.fill(0xFF, 0, 32);
			const order = [[AREA1, first, head[2]], ...ids.filter(([a]) => a !== AREA1), [AREA1, head[1], first]];
			await this.fastSession(false, order, { signal, step, refused: null });
		}
		// a block the fast protocol refuses (outside what it serves on this radio) goes through the CPS
		for (const a of refused) {
			const runs = changes(want.bytes, null, writeRanges().filter(([x, y]) => x < a + BLOCK && y > a)
				.map(([x, y]) => [Math.max(x, a), Math.min(y, a + BLOCK)]));
			for (const [sector, r] of runs) await this.writeSector(sector, r);
		}
		return { bytes, sectors: plan.length, plan };
	}

	async fastSession(staged, blocks, { signal, step, refused }) {
		let open = false;
		try {
			await this.fl.begin(staged);
			open = true;
			for (const [a, b, base] of blocks) {
				if (signal?.aborted) throw new TransportError("stopped");
				try {
					await this.fl.write(a, b, base);
				} catch (e) {
					// the ID database has no way round: its blocks are all written or the write fails
					if (!refused || !(e instanceof FastError && e.reason === REASON.RANGE)) throw e;
					note("fast write refused a block: the CPS writes it", { addr: a });
					refused.push(a);
				}
				step();
			}
			await this.fl.commit();
		} catch (e) {
			// a BEGIN refused leaves alone the session that holds the radio; one never answered may have opened ours
			if (open || (e instanceof FastError && e.status === "no answer")) await this.fl.abort();
			if (e instanceof FastError) {
				if (e.status === "no answer") throw new TransportError("write_no_answer", { addr: 0, step: e.what });
				if (e.reason === REASON.STORAGE) throw new TransportError("storage_foreign", { addr: 0 });
				throw new TransportError("write_refused", { addr: 0, step: `${e.what} (${e.message})` });
			}
			throw e;
		}
		if (!staged) return;
		// the radio copies one staged block per pass of its host link task
		const until = Date.now() + 5000 + blocks.length * 2000;
		for (;;) {
			const st = await this.fl.status();
			if (st.state === 4) return;
			if (st.state === 5) throw new TransportError("write_refused", { addr: 0, step: `commit (reason ${st.reason})` });
			if (Date.now() > until) throw new TransportError("write_no_answer", { addr: 0, step: "commit" });
			await sleep(50);
		}
	}

	// Each written block's CRC on the radio against the bytes written. The VFO pair shows the live VFOs, so a block
	// holding it that differs is read and compared without them
	async fastVerify(plan, { progress }) {
		const sums = await this.fastSums(plan.map(([a]) => a).sort((x, y) => x - y));
		let done = 0;
		for (const [a, b] of plan) {
			if (sums.get(a).crc !== crc32(b)) {
				const live = a < VFOS[1] && a + BLOCK > VFOS[0] ? await this.fl.read(a) : null;
				const bad = live ? live.findIndex((x, i) => x !== b[i] && !(a + i >= VFOS[0] && a + i < VFOS[1])) : 0;
				if (bad >= 0) throw new TransportError("verify_failed", { addr: a + bad });
			}
			progress(++done, plan.length);
		}
	}

	// End the session: the radio reloads the codeplug (C 5) and shows the new channels without a restart
	async finish() {
		await this.link.cpsClose();
	}

	async close() {
		try {
			await this.stream.close?.();
		} catch {
			// already gone
		}
	}

	// The radio's port went away since it was opened (unplugged, or the radio restarted and came back as a new port):
	// nothing sent on this transport reaches it any more
	get lost() {
		return !!this.stream.lost;
	}
}

// A copy of img's block at a when its CRC-32 is crc (the radio's), else null
function known(img, a, crc) {
	const b = img?.bytes.length >= a + BLOCK ? img.bytes.subarray(a, a + BLOCK) : null;
	return b && crc32(b) === crc ? b.slice() : null;
}

// LZ4 stream bytes for a block (what the fast protocol sends): a patch of base when it's given and shorter
// Estimated seconds for a transfer of n bytes; blocks: 4 KB blocks the fast protocol writes (each an erase and two
// programs on the radio, about 0.15 s)
export function estimate(n, cable, blocks = 0) {
	return Math.ceil(n / (cable ? 9000 : 150000) + blocks * 0.15) + 1;
}
