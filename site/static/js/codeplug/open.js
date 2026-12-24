// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What a codeplug file holds and the image in it: the one opener of the Codeplug Editor and the Tools page. Takes a
// codeplug image, the USB network codeplug.bin, a dump of a radio's data flash, a radio backup bundle and the text
// formats. A file in another layout (a stock TYT-family codeplug, docs/spec/codeplug-stock-tyt.md, or a stock DM-32UV
// one, dm32-stock-codeplug.md) is converted, or reported as foreign.

import { CodeplugImage, TFTP_SIZE } from "./image.js";
import { openBundle, bundleFolder } from "../flasher/backup.js";
import { unzip } from "../flasher/zip.js";
import { startsWith, toHex } from "../flasher/bytes.js";
import { classify, locate, codeplugPlaces, savedSize, isEmptySave } from "./detect.js";
import { importStock, STOCK, RDT_MD380 } from "./stock_tyt.js";
import { DM32_STOCK, importStock as importDm32 } from "./stock_baofeng.js";
import { empty, encode } from "./model.js";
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

export function imageFrom(bytes) {
	return CodeplugImage.from(bytes.subarray(0, Math.min(bytes.length, savedSize(bytes))));
}

const isStock = (layout) => !!STOCK[layout] || layout === DM32_STOCK;

// What a codeplug image or data flash dump holds, as openFile returns it. at: where it is (locate)
//   {kind: "image", image, board}: the open-firmware layout, or blank
//   {kind: "converted", from, model, image, counts, notes, board}: a stock codeplug, converted. model is the editing
//     model (on a blank image), image its encoding; notes are {code, n} with qdmr.js's note codes
//   {kind: "foreign", format, board}: a layout the editor can't read ("tyt-uv380-rdt" or "unknown")
export function fromBytes(bytes, board = null, at = locate(bytes)) {
	const { layout, base, end } = at;
	if (layout === "openfw" || layout === "blank") return { kind: "image", image: imageFrom(bytes.subarray(base, Math.min(end, bytes.length))), board };
	if (isStock(layout)) {
		const model = empty();
		const { counts, notes } = STOCK[layout] ? importStock(model, bytes, layout) : importDm32(model, bytes);
		return { kind: "converted", from: layout, model, image: encode(model), counts, notes, board };
	}
	return { kind: "foreign", format: layout, board };
}

// The codeplug in a radio backup: at the radio's own address in its memory chip's part. An SPI NAND's part is not
// read: the firmware's sector map moves the codeplug's sectors about in it
function fromBundle({ meta, parts }, radios) {
	const board = meta?.radio?.board || null, onRfoundry = meta?.firmware_now?.kind === "rfoundry";
	const spi = parts.get("spi-flash");
	const chip = spi || parts.get("c7000-data") || parts.get("c7000-data-start");
	// a firmware or calibration backup, or one whose radio keeps its channels elsewhere: the report names its parts
	const none = () => new FileError("backup_no_codeplug", { board, parts: [...parts.keys()].slice(0, 10), spi: spi?.data.length ?? 0 });
	if (!chip || chip.data.length < TFTP_SIZE) throw none();
	// an HR_C7000 radio's data flash can hold both codeplugs, at two addresses: the one of the firmware the radio ran
	if (!spi && !onRfoundry) {
		const stock = classify(chip.data);
		if (stock.layout === DM32_STOCK) return fromBytes(chip.data, board, { ...stock, base: 0, end: Infinity });
	}
	const places = codeplugPlaces(radios, board);
	const at = locate(chip.data, places);
	// nothing at the radio's address: address 0 says nothing of a radio that keeps its codeplug elsewhere
	if (at.layout !== "openfw" && (!spi || !places.some((p) => p.base === 0))) throw none();
	return fromBytes(chip.data, board, at);
}

// {kind: "image" | "converted" | "foreign" | "yaml" | "csv" | "chirp" | "chirp-img" | "csv-set", ...} from a file the
// user picked (fromBytes for the first three). radios: radios.json's, for where each keeps its codeplug in a dump;
// without them only one that starts at 0 is found
export async function openFile(name, bytes, { radios = [] } = {}) {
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
	// a codeplug image, the USB network codeplug.bin, a data flash dump, or a TYT MD-380 CPS file or memory image
	if (bytes.length >= TFTP_SIZE) {
		const at = locate(bytes, codeplugPlaces(radios));
		if (at.layout === "blank" && !isEmptySave(bytes)) throw new FileError("unknown_file", fileFacts(name, bytes));
		return fromBytes(bytes, null, at);
	}
	if (bytes.length === RDT_MD380 || bytes.length === 0x40000) {
		const f = fromBytes(bytes);
		if (f.kind === "converted") return f;
	}
	throw new FileError("unknown_file", fileFacts(name, bytes));
}
