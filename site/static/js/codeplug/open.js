// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What a codeplug file holds and the image in it: the one opener of the Codeplug Editor and the Tools page. Takes a
// codeplug image, the USB network codeplug.bin, a dump of a radio's data flash, a radio backup bundle and the text
// formats. A file in another layout detect.js knows is converted, or reported as foreign.

import { CodeplugImage, EE, SETTINGS_AREA, TFTP_SIZE } from "./image.js";
import { openBundle, bundleFolder } from "../flasher/backup.js";
import { unzip } from "../flasher/zip.js";
import { startsWith, toHex } from "../flasher/bytes.js";
import { classify, locate, codeplugPlaces, lacksPlaces, isStock, savedSize, isEmptySave } from "./detect.js";
import { importStock, STOCK } from "./stock_tyt.js";
import { importStock as importDm32 } from "./stock_baofeng.js";
import { importG77, BadG77, G77_SIZE } from "./g77.js";
import { empty, encode } from "./model.js";
import { decodeArea } from "./kv.js";
import { extent, AREA1, HEADER } from "./iddb.js";
import { isChirp } from "./chirp.js";
import { decodeText } from "./csv.js";
import { isChirpImg } from "./chirp_img.js";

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

// The radio's settings ring and sector journal in a flash dump (docs/spec/settings-store.md 1): no part of a codeplug,
// and they can hold privacy keys and a copy of the settings area with its keys
const RADIO_OWN = [EE + 0x11000, EE + 0x1B000];

export function imageFrom(bytes) {
	const image = CodeplugImage.from(bytes.subarray(0, Math.min(bytes.length, savedSize(bytes))));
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

// What a codeplug image or data flash dump holds, as openFile returns it. at: where it is (locate)
//   {kind: "image", image, board, cut}: the open-firmware layout, or blank. cut: bytes end inside its DMR ID database,
//     and the image has none
//   {kind: "converted", from, model, image, counts, notes, board}: a stock codeplug or a .g77 file, converted.
//     model is the editing model (on a blank image), image its encoding; notes are {code, n} with qdmr.js's note codes
//   {kind: "foreign", format, board}: a layout the editor can't read ("tyt-uv380-rdt" or "unknown")
export function fromBytes(bytes, board = null, at = locate(bytes)) {
	const { layout, base, end } = at;
	if (layout === "openfw" || layout === "blank") {
		const part = bytes.subarray(base, Math.min(end, bytes.length));
		const image = imageFrom(part), cut = extent(part) > part.length;
		if (cut) image.bytes.fill(0xFF, AREA1, AREA1 + HEADER);
		return { kind: "image", image, board, cut };
	}
	if (isStock(layout)) {
		const model = empty();
		const { counts, notes } = STOCK[layout] ? importStock(model, bytes, layout) : importDm32(model, bytes);
		return { kind: "converted", from: layout, model, image: encode(model), counts, notes, board };
	}
	return { kind: "foreign", format: layout, board };
}

// The codeplug in a radio backup, at the radio's own address in its memory chip's part. An SPI NAND's part is not read:
// the firmware's sector map moves the codeplug's sectors about in it
function fromBundle({ meta, parts }, radios) {
	const board = meta?.radio?.board || null, onRfoundry = meta?.firmware_now?.kind === "rfoundry";
	const spi = parts.get("spi-flash");
	const chip = (spi || parts.get("c7000-data") || parts.get("c7000-data-start"))?.data;
	// a firmware or calibration backup, or one whose radio keeps its channels elsewhere: the report names its parts
	const none = () => new FileError("backup_no_codeplug", { board, parts: [...parts.keys()].slice(0, 10), size: chip?.length ?? 0 });
	if (!chip || chip.length < TFTP_SIZE) throw none();
	const zero = { ...classify(chip), base: 0, end: Infinity };
	// an HR_C7000 radio's data flash can hold both codeplugs: a backup taken while the radio didn't run RadioFoundry
	// never gives RadioFoundry's, which may be an old one
	if (!spi && !onRfoundry) {
		if (isStock(zero.layout)) return fromBytes(chip, board, zero);
		throw none();
	}
	if (lacksPlaces(chip, radios)) throw new FileError("no_radio_data");
	const at = locate(chip, codeplugPlaces(radios || [], board));
	if (at.layout === "openfw") return fromBytes(chip, board, at);
	// a radio that has no RadioFoundry codeplug yet keeps the stock one in its memory chip. One that is there but can't be
	// read is never passed over for it
	if (spi && at.layout === "blank" && isStock(zero.layout)) return fromBytes(chip, board, zero);
	if (at.layout === "unknown" || (at.layout !== "blank" && spi)) return fromBytes(chip, board, at);
	throw none();
}

// {kind: "image" | "converted" | "foreign" | "yaml" | "csv" | "chirp" | "chirp-img" | "csv-set", ...} from a file the
// user picked (fromBytes for the first three). radios: radios.json's (registry.js), for where each keeps its codeplug in
// a dump. Without them (they didn't load) a file that takes them is refused, never opened as the wrong codeplug
export async function openFile(name, bytes, { radios = null } = {}) {
	if (startsWith(bytes, "PK\u0003\u0004")) {
		// a radio backup, or the editor's own .zip of CSV tables
		const entries = await unzip(bytes);
		if (bundleFolder(entries) === null) {
			const files = [...entries].filter(([n]) => /\.csv$/i.test(n)).map(([n, d]) => ({ name: n.replace(/^.*\//, ""), text: decodeText(d) }));
			if (!files.length) throw new FileError("unknown_file", fileFacts(name, bytes, { entries: entries.size, types: [...new Set([...entries.keys()].map(extOf))].slice(0, 10) }));
			return { kind: "csv-set", files };
		}
		return fromBundle(await openBundle(bytes), radios);
	}
	if (/\.ya?ml$/i.test(name)) return { kind: "yaml", text: new TextDecoder().decode(bytes) };
	if (/\.(csv|txt)$/i.test(name)) {
		const text = decodeText(bytes);
		return { kind: isChirp(text) ? "chirp" : "csv", text };
	}
	if (/\.img$/i.test(name) && isChirpImg(bytes)) return { kind: "chirp-img", bytes };
	if (startsWith(bytes, "OutSecurityBin")) throw new FileError("firmware_not_codeplug");
	// a codeplug image, the USB network codeplug.bin or a data flash dump
	if (bytes.length >= TFTP_SIZE) {
		if (lacksPlaces(bytes, radios)) throw new FileError("no_radio_data");
		const at = locate(bytes, codeplugPlaces(radios || []));
		if (at.layout === "blank" && !isEmptySave(bytes)) throw new FileError("unknown_file", fileFacts(name, bytes));
		return fromBytes(bytes, null, at);
	}
	// shorter: a CPS file or memory image in the 256 KB layout, or a dump of a small memory chip
	if (bytes.length >= 0x40000) {
		const at = locate(bytes);
		if (STOCK[at.layout]) return fromBytes(bytes, null, at);
	}
	const named = /\.g77$/i.test(name);
	if (named || bytes.length === G77_SIZE) {
		const model = empty();
		try {
			const { counts, notes } = importG77(model, bytes);
			return { kind: "converted", from: "g77", model, image: encode(model), counts, notes, board: null };
		} catch (e) {
			if (!(e instanceof BadG77)) throw e;
			throw new FileError(named ? "bad_g77" : "unknown_file", fileFacts(name, bytes, { g77: e.message }));
		}
	}
	throw new FileError("unknown_file", fileFacts(name, bytes));
}
