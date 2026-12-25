// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 radios' program flash, seen from the web flasher: what a read of it holds (RadioFoundry, stock firmware, the
// codec and where), the codec slot RadioFoundry boots from, and the bytes an install writes. A port of tools/hrc7000_codec.py
// (locate, slot_bytes, parse_slot, the stock-file windows); the layout and the codec profiles come from that file and
// stub/stubtool.py through data/flash-boards.json ("c7000"), so the two read the same table.
//
// Program flash, as offsets from 0x03000000 (1 MB):
//   0x00000 .. 0x0C000   the Baofeng bootloader: never written. On a board the boot ROM starts directly (rom_entry) the
//                        original firmware starts here, after the boot ROM's flag sector at 0, which an install
//                        writes last (c7000ui.js installWrite)
//   0x0C000 .. slot      the application (stock firmware, or RadioFoundry)
//   slot .. 0x100000     RadioFoundry's codec slot: a 128-byte header, the radio's own stock codec code and tables, and
//                        the relocation list: the words the firmware moves when it copies the code to its window
//                        (platform/hrc7000/codec_slot.h, docs/spec/codec-placement.md)
//
// The codec is DVSI's and Baofeng's. It only ever moves between the user's radio, files and this browser.

import { concat, crc32, sha256, u32le, le32, startsWith } from "./bytes.js";
import { byCodeSha, checkWords } from "./codecmap.js";
import { ECC } from "./stub.js";

// code: as stockfw.js StockError's, for the page's explanation (explain.js) and the error report; "image" is a
// RadioFoundry image the codec slot can't take (the user's own build), not a vendor file
export class CodecError extends Error {
	constructor(message, code = "internal") {
		super(message);
		this.name = "CodecError";
		this.code = code;
	}
}

const HEAD = 64;	// the tables are found by the CRC-32 of their first 64 bytes, then checked by SHA-256
const ENTRIES = 7;

const find = (buf, pat, from = 0) => {
	outer: for (let i = from; i + pat.length <= buf.length; i++) {
		for (let k = 0; k < pat.length; k++) if (buf[i + k] !== pat[k]) continue outer;
		return i;
	}
	return -1;
};

export const sigBytes = (c) => concat(le32(c.codec_sig[0]), le32(c.codec_sig[1]));
// The boards whose stock files and program memory give this board its codec, preferred first (codec_boards: a second
// SoC that runs the first SoC's codec, packed as on the first, then its own; hrc7000_codec.py BOARDS), and their profiles
export const codecBoards = (c, boardId) => c.boards[boardId]?.codec_boards || [boardId];
// the other boards of codecBoards: the ones this board takes its codec from
export const codecDonors = (c, boardId) => codecBoards(c, boardId).filter((b) => b !== boardId);
export const profilesFor = (c, boardId) => {
	const ids = codecBoards(c, boardId);
	return c.profiles.filter((p) => ids.includes(p.board));
};

// The size of the board's whole program flash (the DB25-D's is 2 MB), and the first progmem_size bytes of a read of it,
// which is where the codec and the profiles' addresses lie
export const totalSize = (c, boardId) => c.boards[boardId]?.progmem_size || c.progmem_size;
// A whole read of the data memory: the board's SPI NOR (radios.json backup.spi_size, 0 on a board with a NAND), else
// the memory's usual size. Reading past a smaller chip's end only wraps around to its start
export const dataMemSize = (radio, mem, usual) => (mem === "q128" && radio?.backup?.spi_size) || usual;
export const lowPart = (c, progmem) => (progmem.length > c.progmem_size ? progmem.subarray(0, c.progmem_size) : progmem);

// A known codec anywhere in a program flash read: each stock version puts it at its own addresses. Returns
// {profile, codeAddr, tablesAddr, code, tables} (addresses as flash offsets) or null.
export async function locateCodec(progmem, c, boardId) {
	const profs = profilesFor(c, boardId);
	if (progmem.length !== c.progmem_size || !profs.length) return null;
	const sig = sigBytes(c);
	let heads = null;
	for (let at = find(progmem, sig); at >= 0; at = find(progmem, sig, at + 1)) {
		if (at % 4) continue;
		// stock versions with the same codec bytes (DM-32 037, 039, 040) are told apart by where they put it
		const here = (p) => p.stock_file?.code === c.progmem_base + at;
		// a profile without codec hashes (a stock file known only by its whole-file hash) can't be found in a read
		for (const p of [...profs.filter(here), ...profs.filter((p) => !here(p))].filter((p) => p.code_sha256)) {
			const code = progmem.subarray(at, at + p.code_len);
			if (code.length !== p.code_len || (await sha256(code)) !== p.code_sha256) continue;
			if (!heads) {
				heads = new Map();
				for (let i = 0; i + HEAD < progmem.length; i += 4) {
					const h = crc32(progmem.subarray(i, i + HEAD));
					if (!heads.has(h)) heads.set(h, []);
					heads.get(h).push(i);
				}
			}
			for (const t of heads.get(p.tables_head_crc) || []) {
				const tables = progmem.subarray(t, t + p.tables_len);
				if (tables.length === p.tables_len && (await sha256(tables)) === p.tables_sha256)
					return { profile: p, codeAddr: at, tablesAddr: t, code: code.slice(), tables: tables.slice(), codeSha: p.code_sha256 };
			}
		}
	}
	return null;
}

// The flash offset of the first codec signature on a word boundary in buf[from, to), or -1. A stock build whose codec
// is a compile no profile describes (the DB25-D's 020: other code bytes, another RAM address) still starts with it,
// which tells "a codec RadioFoundry has no recipe for" from "no codec at all". The signature alone never makes a codec usable.
export function codecSignature(buf, c, from = 0, to = buf.length) {
	const sig = sigBytes(c);
	for (let at = find(buf, sig, from); at >= 0 && at + sig.length <= to; at = find(buf, sig, at + 1)) if (at % 4 === 0) return at;
	return -1;
}

// A stock file not known by its SHA-256, laid out as the radio would hold it (after the header its profiles give, at
// the application start) and searched as a program flash read is: a re-release that carries a known codec unchanged
// is accepted by the codec's own hashes, anything else is not
async function locateInFile(data, c, boardId) {
	const at = c.app_base - c.progmem_base;
	for (const hdr of new Set(profilesFor(c, boardId).map((p) => p.stock_header ?? c.stock_header))) {
		const body = data.subarray(hdr);
		if (body.length > c.progmem_size - at) continue;
		const progmem = new Uint8Array(c.progmem_size).fill(0xFF);
		progmem.set(body, at);
		const got = await locateCodec(progmem, c, boardId);
		if (got) return got;
	}
	return null;
}

const supported = (c, boardId) => {
	const names = profilesFor(c, boardId).filter((x) => x.stock_file).map((x) => x.name);
	return names.length ? ` (supported: ${names.join(", ")})` : "";
};

// The codec out of a Baofeng stock firmware file ("BFUV32-V2", file offset = address - 0x0300C000 + 0x100; the DB25-D's
// are plain), or out of a program flash backup (1 or 2 MB). A file is known by its SHA-256 or, failing that, by the
// codec's hashes wherever it holds it. Returns the same shape as locateCodec, or throws with what the file is.
export async function codecFromFile(data, c, boardId) {
	if (data.length === c.progmem_size || data.length === totalSize(c, boardId)) {
		const low = lowPart(c, data);
		const got = await locateCodec(low, c, boardId);
		if (got) return got;
		// a backup without a codec known for this radio: one of a build without a recipe, or another radio's backup
		const hasCodec = codecSignature(low, c, c.app_start, c.boards[boardId].slot[0]) >= 0;
		throw new CodecError(hasCodec
			? `this program memory backup holds a stock codec build RadioFoundry has no recipe for; take the codec from a stock firmware file${supported(c, boardId)}`
			: "this program memory backup contains no codec recognized for this radio", hasCodec ? "unmapped" : "not-vendor");
	}
	const sha = await sha256(data);
	const p = profilesFor(c, boardId).find((x) => x.stock_file?.sha256 === sha);
	if (!p) {
		const got = await locateInFile(data, c, boardId);
		if (got) return got;
		const hasCodec = codecSignature(data, c) >= 0;
		throw new CodecError(hasCodec
			? `this file holds a codec build RadioFoundry has no recipe for${supported(c, boardId)}`
			: `not a stock firmware file the codec can be taken from${supported(c, boardId)}`, hasCodec ? "unmapped" : "not-vendor");
	}
	// the whole file is identified by its SHA-256 above; the codec hashes, where the profile has them, check the carve too
	const hdr = p.stock_header ?? c.stock_header;
	const off = (a) => a - c.app_base + hdr;
	const code = data.slice(off(p.stock_file.code), off(p.stock_file.code) + p.code_len);
	const tables = data.slice(off(p.stock_file.tables), off(p.stock_file.tables) + p.tables_len);
	if (code.length !== p.code_len || tables.length !== p.tables_len || u32le(code, 0) !== c.codec_sig[0] || u32le(code, 4) !== c.codec_sig[1] ||
		(p.code_sha256 && (await sha256(code)) !== p.code_sha256) || (p.tables_sha256 && (await sha256(tables)) !== p.tables_sha256))
		throw new CodecError("the codec areas in this file do not match");
	return { profile: p, codeAddr: p.stock_file.code - c.progmem_base, tablesAddr: p.stock_file.tables - c.progmem_base, code, tables,
		codeSha: await sha256(code) };
}

const align4 = (n) => (n + 3) & ~3;
const fitsRun = (lay, len) => len <= lay.run[1] - lay.run[0];

// The codec map of a located codec (by its code's SHA-256), or null
export const codecMap = (c, got) => (got.codeSha ? byCodeSha(c.codec_maps, got.codeSha)[0] || null : null);

// The slot contents (hrc7000_codec.slot_bytes): header, code, tables (4-byte aligned), the relocation list from the
// build's codec map (the firmware runs the code at its window's start). The code and tables stay the stock bytes.
export function slotBytes(c, boardId, got) {
	const { profile: p, code, tables } = got;
	const lay = c.boards[boardId];
	const codeOff = c.slot_header;
	const tabOff = codeOff + align4(code.length);
	if (!(lay.tables[0] <= p.tables_ram && p.tables_ram + tables.length <= lay.tables[1])) throw new CodecError("table address outside the reserved modem SRAM window");
	const m = codecMap(c, got);
	if (!m) throw new CodecError("no codec map for this build: its code can't be moved to the board's codec window", "unmapped");
	if (m.code.run !== p.run || m.code.len !== code.length) throw new CodecError(`the codec map of ${p.name} doesn't match its profile`);
	if (!fitsRun(lay, code.length)) throw new CodecError("the codec is bigger than the board's codec window");
	if ((lay.run[0] - p.run) % 4) throw new CodecError("the codec window would change the code's word alignment");
	checkWords(code, m);
	const rels = m.self_refs.map((r) => r.off).sort((a, b) => a - b);
	const relOff = tabOff + align4(tables.length);
	const relBytes = concat(...rels.map(le32));
	const crc = crc32(relBytes, crc32(tables, crc32(code)));
	const words = [c.slot_magic, c.slot_version, codeOff, code.length, p.run, tabOff, tables.length, p.tables_ram,
		...p.entries, p.tag, crc, relOff, rels.length];
	const out = new Uint8Array(relOff + relBytes.length).fill(0xFF);
	out.fill(0, 0, codeOff);
	words.forEach((w, i) => out.set(le32(w), 4 * i));
	out.set(code, codeOff);
	out.set(tables, tabOff);
	out.set(relBytes, relOff);
	if (out.length > lay.slot[1] - lay.slot[0]) throw new CodecError("the codec does not fit the codec slot");
	return out;
}

// A slot's own checks, whatever board it is for: magic, version (a version 1 slot, from before the code moved, is
// refused: the codec is merged again), parts inside it, CRC, signature. Returns its fields, code and tables, or null
async function readSlot(c, slot) {
	if (!slot || slot.length < c.slot_header) return null;
	const w = (i) => u32le(slot, 4 * i);
	const version = w(1);
	if (w(0) !== c.slot_magic || version !== c.slot_version) return null;
	const [codeOff, codeLen, run, tabOff, tabLen, tabRam] = [w(2), w(3), w(4), w(5), w(6), w(7)];
	if (codeOff < c.slot_header || !codeLen || codeOff + codeLen > slot.length || tabOff + tabLen > slot.length) return null;
	const code = slot.subarray(codeOff, codeOff + codeLen), tables = slot.subarray(tabOff, tabOff + tabLen);
	const [relOff, relCount] = [w(17), w(18)];
	if (relCount > c.slot_rel_max || relOff % 4 || relOff + 4 * relCount > slot.length) return null;
	const rels = Array.from({ length: relCount }, (_, i) => u32le(slot, relOff + 4 * i));
	const crc = crc32(slot.subarray(relOff, relOff + 4 * relCount), crc32(tables, crc32(code)));
	const end = Math.max(tabOff + tabLen, relOff + 4 * relCount);
	if (crc !== w(16) || u32le(code, 0) !== c.codec_sig[0] || u32le(code, 4) !== c.codec_sig[1]) return null;
	return { version, run, tabRam, code, tables, rels, end, tag: w(15), crc: w(16), entries: Array.from({ length: ENTRIES }, (_, i) => w(8 + i)) };
}

// A slot read back (from the radio, a backup or this browser), checked as above and against the board's windows.
// Returns {length, version, tag, crc, codeSha, name} or null.
export async function parseSlot(c, boardId, slot) {
	const r = await readSlot(c, slot);
	if (!r) return null;
	const lay = c.boards[boardId];
	if (lay && !(fitsRun(lay, r.code.length) && lay.tables[0] <= r.tabRam && r.tabRam + r.tables.length <= lay.tables[1])) return null;
	const codeSha = await sha256(r.code);
	const known = profilesFor(c, boardId).find((p) => p.code_sha256 === codeSha);
	return { length: r.end, version: r.version, tag: r.tag, crc: r.crc, codeSha, name: known?.name || null };
}

const RFOUNDRY_MARK = new TextEncoder().encode("RadioFoundry");
// Builds flashed before the project was renamed carry the old name in the same place: still RadioFoundry firmware
const LEGACY_MARK = new TextEncoder().encode("OpenDigitalRadio");

// What a program flash read holds: {firmware: "rfoundry" | "stock" | "empty" | "unknown", slot: parseSlot() | null,
// codec: locateCodec() | null (the stock codec in the application area), otherCodec: whether firmware that isn't RadioFoundry
// carries a codec no profile describes (a stock version without a recipe)}
export async function analyze(progmem, c, boardId) {
	const app = progmem.subarray(c.app_start, c.boards[boardId].slot[0]);
	const slotRaw = progmem.subarray(c.boards[boardId].slot[0], c.boards[boardId].slot[1]);
	const slot = await parseSlot(c, boardId, slotRaw);
	const found = await locateCodec(lowPart(c, progmem), c, boardId);
	// a known stock build whose codec has no map yet can't be put in the slot (slotBytes): the backup still completes, and
	// the codec step asks for a stock file as for a codec it doesn't know
	const codec = found && codecMap(c, found) ? found : null;
	const firmware = app.subarray(0, 4096).every((b) => b === 0xFF) ? "empty"
		: isRfoundry(app) ? "rfoundry" : found ? "stock" : "unknown";
	const otherCodec = (firmware === "unknown" && codecSignature(app, c) >= 0) || (!!found && !codec);
	return { firmware, slot, slotBytes: slot ? slotRaw.slice(0, slot.length) : null, codec, otherCodec };
}

// The codec decision for an install. have: {slotInFlash, movedSlot, donorSlot, savedSlot, flashCodec, fileCodec} (any may
// be null): slots (Uint8Array) or located codecs; movedSlot: a version 1 slot rebuilt by c7000v1.js (temporary);
// donorSlot: the slot this browser kept for a board this one takes its codec from (codecDonors: a second SoC gets the main
// SoC's, byte for byte), preferred to the board's own stock codec, taken only when its codec is a known build; fileCodec either: a merged image's slot, or a codec out of a
// stock file. Returns {mode: "keep" | "write" | "none", slot, why, source}.
export async function decide(c, boardId, { slotInFlash = null, movedSlot = null, donorSlot = null, savedSlot = null, flashCodec = null, fileCodec = null, allowNone = false } = {}) {
	if (slotInFlash) return { mode: "keep", slot: null, source: "flash", why: "keep" };
	if (movedSlot) return { mode: "write", slot: movedSlot, source: "moved" };
	// only a codec a profile knows (by its code's SHA-256): never a slot practice mode left under that board's name
	const donor = donorSlot && codecDonors(c, boardId).length && (await parseSlot(c, boardId, donorSlot));
	if (donor?.name) return { mode: "write", slot: donorSlot, source: "first", name: donor.name, tag: donor.tag };
	if (flashCodec) return { mode: "write", slot: slotBytes(c, boardId, flashCodec), source: "radio", name: flashCodec.profile.name, tag: flashCodec.profile.tag };
	if (savedSlot && (await parseSlot(c, boardId, savedSlot))) return { mode: "write", slot: savedSlot, source: "browser" };
	if (fileCodec instanceof Uint8Array && (await parseSlot(c, boardId, fileCodec))) return { mode: "write", slot: fileCodec, source: "image" };
	if (fileCodec?.profile) return { mode: "write", slot: slotBytes(c, boardId, fileCodec), source: "file", name: fileCodec.profile.name };
	if (allowNone) return { mode: "none", slot: null, source: null };
	return null;
}

// What to write: [start offset, bytes] in whole sectors. keep: the image only, the slot's sectors stay as they are.
// write: the image, 0xFF up to the slot, then the slot, 0xFF to the end of flash (the old slot's tail goes).
export function target(c, boardId, image, slot = null) {
	const lay = c.boards[boardId];
	const room = lay.slot[0] - c.app_start;
	if (image.length > room) throw new CodecError(`the image (${image.length} bytes) runs into the codec slot (${room} bytes free)`, "image");
	if (u32le(image, 0) === 0 || new Set(image.subarray(0, 64)).size < 2) throw new CodecError("this file is not a firmware image", "image");
	const end = slot ? c.app_end : c.app_start + Math.ceil(image.length / c.sector) * c.sector;
	const out = new Uint8Array(end - c.app_start).fill(0xFF);
	out.set(image, 0);
	if (slot) out.set(slot, room);
	return [c.app_start, out];
}

// The program memory of a radio on its original firmware, from that firmware's file (one the page identified for this
// radio: vendorfile.js kind "codec"), as restoreTarget takes it: the application after the file's header (a
// "BFUV32-V2" file's 256 bytes; the DB25-D's are plain) at the application start, everything else erased. The codec
// slot goes with it, which the original firmware never reads. A program memory backup is taken as it is. So a radio
// goes back to its original firmware from its vendor file, without a backup from before the first installation.
// header: the matched profile's stock_header, where it has its own
export function progmemFromFile(c, boardId, data, header = undefined) {
	if (data.length === c.progmem_size || data.length === totalSize(c, boardId)) return lowPart(c, data);
	const body = data.subarray(header ?? (startsWith(data, c.stock_magic) ? c.stock_header : 0));
	const room = c.app_end - c.app_start;
	if (body.length > room) throw new CodecError(`the firmware (${body.length} bytes) is larger than the application area (${room} bytes)`, "internal");
	const progmem = new Uint8Array(c.progmem_size).fill(0xFF);
	progmem.set(body, c.app_start);
	return progmem;
}

// A whole program flash read of this radio that holds no codec RadioFoundry knows (a stock build without a profile, a
// radio already on another firmware): the bootloader's ID string in its first 48 KB names the radio, and the application
// area holds something. Not a source for the codec, but a restore puts it back as it is, as a backup's program memory
export function isProgmemDump(data, c, boardId) {
	if (data.length !== totalSize(c, boardId) || bootloaderModel(c, data) !== boardId) return false;
	const app = data.subarray(c.app_start, Math.min(data.length, c.app_start + 4096));
	return app.some((b) => b !== 0xFF) && app.some((b) => b !== 0x00);
}

// A firmware file a board's registry entry names by its SHA-256 (board.toml [[flash.restore_files]]): {board, name,
// variants, chips}, or null. It tells the radio and the hardware versions the file runs on, which nothing in the codec
// can: a restore source, whether or not the codec has a profile
export function restoreFile(c, sha) {
	for (const [board, b] of Object.entries(c.boards)) {
		const f = (b.restore_files || []).find((x) => x.sha256 === sha);
		if (f) return { board, ...f };
	}
	return null;
}

// Whether a program flash read holds RadioFoundry
export const isRfoundry = (data) => find(data, RFOUNDRY_MARK) >= 0 || find(data, LEGACY_MARK) >= 0;

// What may be a whole program flash read of this radio: the right size, and neither another radio's nor RadioFoundry's.
// Enough to offer it for mapping, never to restore it. Deliberately no check of what is in it: one that guesses wrong
// hides the offer from the user whose firmware is needed
export function maybeProgmemDump(data, c, boardId) {
	return !!c.boards[boardId] && data.length === totalSize(c, boardId) && [null, undefined, boardId].includes(bootloaderModel(c, data)) && !isRfoundry(data);
}

// A program flash backup put back: the application area and the slot, exactly (the bootloader isn't written)
export function restoreTarget(c, progmem) {
	if (progmem.length < c.progmem_size) throw new CodecError("not a whole program memory backup", "damaged");
	return [c.app_start, progmem.slice(c.app_start, c.app_end)];
}

// Which radio a program flash read belongs to, by the Baofeng bootloader's ID string in its first 48 KB
// (tools/serial_loader.py MODELS): a board id, or null
export function bootloaderModel(c, head) {
	const text = new TextDecoder("latin1").decode(head.subarray(0, Math.min(head.length, c.app_start)));
	for (const [id, b] of Object.entries(c.boards)) if (b.bootloader_id && text.includes(b.bootloader_id)) return id;
	return null;
}

// The factory calibration in a data flash's stock codeplug area, by the board profile's rule (calibration: {area,
// page_id}, board.toml [flash.stub]): the first 4 KB page from 0x1000 below area whose last byte (its logical ID) is
// page_id. Returns its address in area, or -1.
export function findCalibration(area, { area: end, page_id: id }) {
	for (let a = 0x1000; a + 0x1000 <= Math.min(area.length, end); a += 0x1000) if (area[a + 0xFFF] === id) return a;
	return -1;
}

// Which of a NAND radio's calibration copies ([{where, data}], each a 4 KB sector) to keep: those starting with magic.
// A blank or foreign copy isn't a calibration (a NAND erased after the stock firmware left has none), so with one good
// copy only that one is kept, and missing names the other's where. With none good, all are kept: what the places
// that should hold it hold
export function calibrationCopies(copies, magic) {
	const m = new TextEncoder().encode(magic);
	const ok = (d) => m.every((b, i) => d[i] === b);
	const good = copies.filter((p) => ok(p.data));
	return { found: good.length > 0, missing: good.length && good.length < copies.length ? copies.find((p) => !ok(p.data)).where : null,
		keep: good.length ? good : copies };
}

// The NAND's calibration copy: the stock firmware maps its addresses through a table of good blocks, so the copy at
// nand sits that many blocks later for each bad block at or below its own. read(addr) gives the 4 KB at addr. Tries
// nand, then the same offset in each following block, for the first that starts with magic; none: the one at nand
export const NAND_BLOCK = 0x20000, CAL_NAND_TRIES = 8;
export async function findNandCalibration(read, { nand, magic }) {
	const m = new TextEncoder().encode(magic);
	let first = null;
	for (let i = 0; i < CAL_NAND_TRIES; i++) {
		const addr = nand + i * NAND_BLOCK, data = await read(addr);
		first ||= { addr, data };
		if (m.every((b, j) => data[j] === b)) return { addr, data };
	}
	return first;
}

// How long a read through the stub takes, for the backup choices. Pessimistic on purpose: a user who sees a short time
// and waits much longer gives up halfway. The cable runs at 115200 baud, at most 11,520 bytes a second; with the frames
// and the radio's work per sector about 9000 (bench 2026-10-15/17). The radio sends a blank 4 KB sector as its record
// alone; a used one counts whole here, although LZ4 often packs it (a program flash to 57 %), since a codeplug or an
// encrypted firmware may not pack at all. So the time follows the used sectors, which the radio counts by its own
// checksums before any data moves; without that count every sector is taken as used.
export const WIRE_RATE = 9000;
export const LINE_RATE = 11520;	// 115200 baud, 10 bits a byte: no read is faster
export const RECORD = 13;	// a sector record's header and frame
// The best LZ4 does on a used sector, for the short end of a range: a codeplug packed to about a third on the bench
// (2026-10-27), contacts and channel names much the same. How well a memory packs isn't known until it's read
export const BEST_PACK = 0.3;
const SECTOR = 0x1000;

// Seconds to read bytes of a memory. sizing: blankCount's answer for that memory (its blank share is taken for the
// part read); rate: wire bytes a second measured on this radio (never above the line rate); plainRate: bytes a second a
// board states for a whole program memory read (flash.read_rate), used only without a count. Without either the
// estimate takes every sector as used: upTo. With a count, least is the time if every used sector packs as well as
// BEST_PACK: the read takes between least and seconds
export function readSeconds(bytes, { sizing = null, rate = null, plainRate = null } = {}) {
	const sectors = Math.ceil(bytes / SECTOR);
	const wireRate = Math.min(rate || WIRE_RATE, LINE_RATE);
	if (sizing?.sectors) {
		const used = sectors * (1 - sizing.blank / sizing.sectors);
		// the radio's own work per sector, as long as the count took for its share: the read waits for it where it is
		// slower than the cable (a NAND loads each page first), and the read ends with the radio's checksums over the
		// range again
		const scan = (sizing.ms / 1000) * (sectors / sizing.sectors);
		const time = (pack) => Math.max((used * SECTOR * pack + sectors * RECORD) / wireRate, scan) + scan;
		return { seconds: time(1), least: time(BEST_PACK), upTo: false };
	}
	if (plainRate) return { seconds: bytes / plainRate, upTo: false };
	return { seconds: (sectors * (SECTOR + RECORD)) / wireRate, upTo: true };
}

// The blank 4 KB sectors of [start, end), counted by the radio (the stub's sector sums: no flash data crosses the
// cable), window by window. The windows are visited spread over the whole range (a stride coprime to their number), so
// a count the deadline cuts short is still a sample of all of it, not of its start: a large memory keeps its data in
// a few areas. Stops at the deadline (ms) or when stop() turns true, with what it counted: {sectors, blank, ms}, or
// null when it counted nothing. An estimate takes the counted share for the whole range.
export async function blankCount(stub, mem, start, end, { deadline = 8000, stop = () => false, window = 16 } = {}) {
	const t0 = Date.now();
	const span = window * SECTOR, n = Math.ceil((end - start) / span);
	const gcd = (a, b) => (b ? gcd(b, a % b) : a);
	let step = Math.max(1, Math.round(n * 0.618));
	while (gcd(step, n) !== 1) step++;
	let sectors = 0, blank = 0;
	for (let i = 0; i < n && !stop() && Date.now() - t0 < deadline; i++) {
		const a = start + ((i * step) % n) * span;
		// a NAND window holding a page its ECC can't correct has no sums: the count goes on without it
		const sums = await stub.sums(mem, a, Math.min(window, (end - a) / SECTOR)).catch((e) => { if (e.status === ECC) return []; throw e; });
		sectors += sums.length;
		blank += sums.filter((s) => s.blank).length;
	}
	return sectors ? { sectors, blank, ms: Date.now() - t0 } : null;
}
