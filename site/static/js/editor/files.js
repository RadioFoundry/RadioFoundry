// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug files for the editor: what a file holds and the image in it (a codeplug image, a radio backup bundle, the
// USB network codeplug.bin), and the draft the page keeps in the browser between visits. A file in another layout (a
// stock TYT-family codeplug, docs/spec/codeplug-stock-tyt.md, or a stock DM-32UV one, dm32-stock-codeplug.md) is
// converted, or reported as foreign.

import { CodeplugImage, CODEPLUG_SPAN, EE, SETTINGS_AREA, TFTP_SIZE } from "../codeplug/image.js";
import { recordSize, extent, convert, readHeader } from "../codeplug/iddb.js";
import { openBundle, bundleFolder } from "../flasher/backup.js";
import { unzip } from "../flasher/zip.js";
import { startsWith, toHex } from "../flasher/bytes.js";
import { classify } from "../codeplug/detect.js";
import { importStock, STOCK, RDT_MD380 } from "../codeplug/stock_tyt.js";
import { DM32_STOCK, importStock as importDm32 } from "../codeplug/stock_baofeng.js";
import { empty, encode } from "../codeplug/model.js";
import { decodeArea } from "../codeplug/kv.js";
import { isChirp } from "../codeplug/chirp.js";
import { decodeText } from "../codeplug/csv.js";
import { isChirpImg } from "../codeplug/chirp_img.js";

// code: the editor.err.* text; params: what the file was, for the error report (never its contents)
export class FileError extends Error {
	constructor(code, params = undefined) {
		super(code);
		this.name = "FileError";
		this.code = code;
		if (params) this.params = params;
	}
}

// What an unknown file was, for the report: its type by extension, size and first 8 bytes (a format's signature),
// never its name
const extOf = (name) => (/\.([^./]{1,8})$/.exec(name || "")?.[1] || "").toLowerCase();
const fileFacts = (name, bytes, more = {}) => ({ ext: extOf(name), size: bytes.length, head: toHex(bytes.subarray(0, 8)), ...more });

// How far a dump must be kept so the DMR ID database in it stays whole
const idDbTop = extent;

// The radio's settings ring and sector journal in a flash dump (docs/spec/settings-store.md 1): no part of a codeplug,
// and they can hold privacy keys and a copy of the settings area with its keys
const RADIO_OWN = [EE + 0x11000, EE + 0x1B000];

export function imageFrom(bytes) {
	const keep = Math.max(CODEPLUG_SPAN, Math.min(bytes.length, idDbTop(bytes)));
	const image = CodeplugImage.from(bytes.subarray(0, Math.min(bytes.length, keep)));
	image.bytes.fill(0xFF, ...RADIO_OWN);
	return image;
}

// Whether an image has a settings area the editor can't read (damaged, or a later version's): it may hold keys that
// countSecrets doesn't see
export const areaUnreadable = (bytes) => ["bad", "newer"].includes(decodeArea(bytes).state);

// Such an area taken out whole, for a file that leaves this browser without keys
export function dropUnreadable(bytes) {
	if (areaUnreadable(bytes)) bytes.fill(0xFF, ...SETTINGS_AREA);
}

// What a codeplug image or SPI flash dump holds, as openFile returns it:
//   {kind: "image", image, board}: the open-firmware layout, or blank
//   {kind: "converted", from, model, image, counts, notes, board}: a stock codeplug, converted. model is the editing
//     model (on a blank image), image its encoding; notes are {code, n} with qdmr.js's note codes
//   {kind: "foreign", format, board}: a layout the editor can't read ("tyt-uv380-rdt" or "unknown")
export function fromBytes(bytes, board = null) {
	const { layout } = classify(bytes);
	if (layout === "openfw" || layout === "blank") return { kind: "image", image: imageFrom(bytes), board };
	if (STOCK[layout] || layout === DM32_STOCK) {
		const model = empty();
		const { counts, notes } = STOCK[layout] ? importStock(model, bytes, layout) : importDm32(model, bytes);
		return { kind: "converted", from: layout, model, image: encode(model), counts, notes, board };
	}
	return { kind: "foreign", format: layout, board };
}

// {kind: "image" | "converted" | "foreign" | "yaml" | "csv" | "chirp" | "chirp-img" | "csv-set", ...} from a file the user picked (fromBytes
// for the first three)
export async function openFile(name, bytes) {
	if (startsWith(bytes, "PK\u0003\u0004")) {
		// a radio backup, or the editor's own .zip of CSV tables
		const entries = await unzip(bytes);
		if (bundleFolder(entries) === null) {
			const files = [...entries].filter(([n]) => /\.csv$/i.test(n)).map(([n, d]) => ({ name: n.replace(/^.*\//, ""), text: decodeText(d) }));
			if (!files.length) throw new FileError("unknown_file", fileFacts(name, bytes, { entries: entries.size, types: [...new Set([...entries.keys()].map(extOf))].slice(0, 10) }));
			return { kind: "csv-set", files };
		}
		const { meta, parts } = await openBundle(bytes);
		const spi = parts.get("spi-flash");
		// an HR_C7000 radio's backup taken on its stock firmware: its data flash holds the stock codeplug
		const data = parts.get("c7000-data") || parts.get("c7000-data-start");
		if (!spi && data && meta?.firmware_now?.kind !== "rfoundry") {
			const f = fromBytes(data.data, meta?.radio?.board || null);
			if (f.kind === "converted") return f;
		}
		// a firmware or calibration backup, or one whose radio keeps its channels elsewhere: the report names its parts
		if (!spi || spi.data.length < TFTP_SIZE) {
			throw new FileError("backup_no_codeplug", { board: meta?.radio?.board || null, parts: [...parts.keys()].slice(0, 10), spi: spi?.data.length ?? 0 });
		}
		return fromBytes(spi.data, meta?.radio?.board || null);
	}
	if (/\.ya?ml$/i.test(name)) return { kind: "yaml", text: new TextDecoder().decode(bytes) };
	if (/\.(csv|txt)$/i.test(name)) {
		const text = decodeText(bytes);
		return { kind: isChirp(text) ? "chirp" : "csv", text };
	}
	if (/\.img$/i.test(name) && isChirpImg(bytes)) return { kind: "chirp-img", bytes };
	if (startsWith(bytes, "OutSecurityBin")) throw new FileError("firmware_not_codeplug");
	// a codeplug image (0x120000), the USB network codeplug.bin (0xAEE60), a whole data flash dump, or a TYT MD-380
	// CPS file or memory image
	if (bytes.length >= TFTP_SIZE) return fromBytes(bytes);
	if (bytes.length === RDT_MD380 || bytes.length === 0x40000) {
		const f = fromBytes(bytes);
		if (f.kind === "converted") return f;
	}
	throw new FileError("unknown_file", fileFacts(name, bytes));
}

// The bytes Save writes: the image up to the end of its ID database
export function saveBytes(image) {
	return image.bytes.subarray(0, Math.max(CODEPLUG_SPAN, idDbTop(image.bytes)));
}

// A saved file's name without its extension: the codeplug's name and the local date and time, name-YYYY-MM-DD-HHMM, so
// saves taken over time sort and never collide. A name that already ends in one (a dated file, loaded again) gets
// the new one in its place
const DATED = /-\d{4}-\d{2}-\d{2}-\d{4}$/;
export function datedName(name, when = new Date()) {
	const p = (n) => String(n).padStart(2, "0");
	const stamp = `${when.getFullYear()}-${p(when.getMonth() + 1)}-${p(when.getDate())}-${p(when.getHours())}${p(when.getMinutes())}`;
	return `${(name || "codeplug").replace(DATED, "") || "codeplug"}-${stamp}`;
}

// codeplug.bin for the radio's TFTP server (USB network mode, docs/spec/tftp.md 5.2): the codeplug, and the ID database
// in its image layout when there is one, so one file carries both. The radio takes the database part only when the
// client announces the file's size, and only format N below the radio's openfw_end: a format C database goes in the
// file as format N, cut to end (an image address, iddbEnd) as a write to the radio would be
export function tftpBytes(image, end = Infinity) {
	let img = image;
	if (readHeader(img.bytes)?.format === "C") {
		img = image.clone();
		convert(img, "N", { end });
	}
	return img.bytes.slice(0, Math.max(TFTP_SIZE, idDbTop(img.bytes)));
}

export { recordSize };

// --- The draft: the working codeplug kept in this browser (IndexedDB), so a reload doesn't lose edits ---

const DB = "rfoundry-codeplug-editor", STORE = "draft", RADIOS = "radios";

function db() {
	return new Promise((resolve, reject) => {
		const req = indexedDB.open(DB, 2);
		req.onupgradeneeded = () => {
			for (const name of [STORE, RADIOS]) if (!req.result.objectStoreNames.contains(name)) req.result.createObjectStore(name);
		};
		req.onsuccess = () => resolve(req.result);
		req.onerror = () => reject(req.error);
	});
}

async function tx(mode, fn, store = STORE) {
	const d = await db();
	return new Promise((resolve, reject) => {
		const t = d.transaction(store, mode);
		const req = fn(t.objectStore(store));
		t.oncomplete = () => resolve(req?.result);
		t.onerror = () => reject(t.error);
	});
}

export async function saveDraft(draft) {
	try {
		await tx("readwrite", (s) => s.put(draft, "current"));
	} catch {
		// private window or storage blocked: the page works without a draft
	}
}

export async function loadDraft() {
	try {
		return (await tx("readonly", (s) => s.get("current"))) || null;
	} catch {
		return null;
	}
}

export async function clearDraft() {
	try {
		await tx("readwrite", (s) => s.delete("current"));
	} catch {
		// nothing kept
	}
}

// --- Each radio's bytes as last read or written, by its chip UID ---
// A cache only: the fast codeplug protocol checks every block's CRC-32 against the radio before it trusts one, so a
// stale image costs reads, never a wrong write. With it, a new session reads only the blocks that changed and sends a
// changed block as a patch of the radio's (docs/spec/cps-fast.md 3.7): a refreshed ID database in seconds, not minutes

export async function saveRadioImage(uid, bytes) {
	if (!uid) return;
	try {
		await tx("readwrite", (s) => s.put({ bytes, saved: Date.now() }, uid), RADIOS);
	} catch {
		// private window or storage blocked (or full): the next session reads more
	}
}

export async function loadRadioImage(uid) {
	if (!uid) return null;
	try {
		return (await tx("readonly", (s) => s.get(uid), RADIOS))?.bytes || null;
	} catch {
		return null;
	}
}
