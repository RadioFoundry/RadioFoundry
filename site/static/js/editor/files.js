// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug files for the editor: opening one (codeplug/open.js, shared with the Tools page), what Save writes, the USB
// network codeplug.bin, and the draft the page keeps in the browser between visits.

import { TFTP_SIZE } from "../codeplug/image.js";
import { recordSize, extent, convert, readHeader } from "../codeplug/iddb.js";
import { savedSize } from "../codeplug/detect.js";
import { decode, encode, validate } from "../codeplug/model.js";
import { imageFrom } from "../codeplug/open.js";

export { openFile, fromBytes, imageFrom, areaUnreadable, dropUnreadable, FileError } from "../codeplug/open.js";

// The bytes Save writes: the image up to the end of its ID database
export function saveBytes(image) {
	return image.bytes.subarray(0, savedSize(image.bytes));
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
	return img.bytes.slice(0, Math.max(TFTP_SIZE, extent(img.bytes)));
}

export { recordSize };

// --- The draft: the working codeplug kept in this browser (IndexedDB), so a reload doesn't lose edits ---

// What the draft keeps of model m: its bytes, and its records too unless the bytes hold all of it (whole), because
// encode() cuts a value to fit its field. The bytes are also what an older page reads. A copy: the draft is stored later,
// after more edits
export function packDraft(m, whole) {
	let bytes;
	try {
		bytes = saveBytes(encode(m));
	} catch {
		// the settings area is full, which validate() doesn't always see: the codeplug before the edits
		bytes = saveBytes(m.base).slice();
		whole = false;
	}
	if (whole) return { bytes };
	const { base, opened, iddb, ...records } = m;
	return structuredClone({ bytes, records });
}

// The model a draft holds. The page has to open whatever the draft is, so records it can't read (another version's, or
// damaged) are left for the bytes
export function unpackDraft({ bytes, records }) {
	const image = imageFrom(bytes), m = decode(image);
	if (!records) return m;
	const kind = (x) => (Array.isArray(x) ? "array" : typeof x);
	try {
		const out = { ...m, ...records, base: m.base, opened: m.opened, iddb: m.iddb };
		if (Object.keys(m).some((k) => kind(out[k]) !== kind(m[k]))) return m;
		validate(out);
		return out;
	} catch {
		return m;
	}
}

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
