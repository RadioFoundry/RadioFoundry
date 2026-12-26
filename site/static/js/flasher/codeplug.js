// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug formats and conversions: the framework the Tools page and the flasher share. A format knows how to
// recognize a file; a converter turns one format into another. Converters with status "planned" are listed so users
// see what's coming; only "ready" ones run. Adding a conversion is adding an entry here with a convert() function.
// Files are told apart by what they hold (codeplug/detect.js) and opened by the Codeplug Editor's own opener
// (codeplug/open.js), so the two pages take the same files.

import { CODEPLUG_SPAN } from "./backup.js";
import { startsWith } from "./bytes.js";
import { locate, codeplugPlaces, lacksPlaces, isEmptySave, savedSize } from "../codeplug/detect.js";
import { AREA1, HEADER } from "../codeplug/iddb.js";
import { TFTP_SIZE } from "../codeplug/image.js";
import { STOCK, RDT_MD380, RDT_UV380 } from "../codeplug/stock_tyt.js";
import { DM32_STOCK } from "../codeplug/stock_baofeng.js";

// A conversion that can't run: code names its message in the catalog (tools.convert.err.<code>, params filled in);
// the English message stays for tests and reports
const fail = (code, message, params = {}) => Object.assign(new Error(message), { code, params });
const noRadioData = () => fail("no_radio_data", "the data that says where each radio keeps its codeplug did not load");
const notBackup = () => new Error("this file is not a backup created by the radio programming utility");
const isZip = (b) => startsWith(b, "PK\u0003\u0004");

// name: the English name; the Tools page shows tools.format.<id> (formats) and tools.conv.<id> (converters).
// detect(bytes, name, layout): layout() is what the bytes hold (locate), "empty" for an empty codeplug as saved
export const FORMATS = [
	{ id: "rfoundry-backup", name: "RadioFoundry backup bundle (.zip)", detect: isZip },
	{ id: "dfuse", name: "DfuSe file (qdmr binary codeplug)", detect: (b) => startsWith(b, "DfuSe") },
	{ id: "yaml", name: "qdmr YAML codeplug", detect: (b, name) => /\.ya?ml$/i.test(name || "") },
	{ id: "stock-firmware", name: "Stock firmware file (not a codeplug)", detect: (b) => startsWith(b, "OutSecurityBin") },
	{ id: "tyt-stock", name: "Stock TYT-family codeplug: DM-1701, RT84, MD-UV380/390, MD-380 (SPI flash dump or memory image)", detect: (b, name, layout) => b.length > 0x40000 && b.length !== RDT_UV380 && !!STOCK[layout()] },
	{ id: "dm32-stock", name: "Stock Baofeng DM-32UV codeplug (data flash read)", detect: (b, name, layout) => layout() === DM32_STOCK },
	{ id: "openfw-image", name: "Codeplug image in the open-firmware layout (SPI flash dump)", detect: (b, name, layout) => layout() === "openfw" || layout() === "empty" },
	{ id: "tyt-rdt", name: "TYT MD-380 CPS codeplug (.rdt)", detect: (b) => b.length === RDT_MD380 },
	{ id: "tyt-uv380-rdt", name: "TYT MD-UV380 family CPS codeplug (.rdt)", detect: (b) => b.length === RDT_UV380 },
	{ id: "tyt-raw", name: "TYT MD-380 codeplug memory image (256 KB)", detect: (b) => b.length === 262144 },
];

// convert(bytes, name, radios): {name, data}. radios: radios.json's, for where a radio keeps its codeplug in a dump
export const CONVERTERS = [
	{
		id: "backup-to-image", from: "rfoundry-backup", to: "openfw-image", status: "ready",
		name: "Codeplug image from a backup bundle, without encryption keys (the open-firmware layout)",
		convert: (bytes, name, radios) => fromBackup(bytes, radios),
	},
	{
		id: "backup-to-image-keys", from: "rfoundry-backup", to: "openfw-image", status: "ready",
		name: "Codeplug image from a backup bundle, with the codeplug's encryption keys, which anyone with the file can read (the open-firmware layout)",
		convert: (bytes, name, radios) => fromBackup(bytes, radios, true),
	},
	{ id: "stock-to-rfoundry", from: "tyt-stock", to: "openfw-image", status: "ready", name: "Stock codeplug to a RadioFoundry codeplug image (open-firmware layout)", convert: stockToImage },
	{ id: "stock-to-yaml", from: "tyt-stock", to: "yaml", status: "ready", name: "Stock codeplug to qdmr YAML (through the RadioFoundry layout)", convert: stockToYaml },
	{ id: "rdt-to-rfoundry", from: "tyt-rdt", to: "openfw-image", status: "ready", name: "TYT MD-380 CPS file to a RadioFoundry codeplug image", convert: stockToImage },
	{ id: "raw-to-rfoundry", from: "tyt-raw", to: "openfw-image", status: "ready", name: "TYT MD-380 memory image to a RadioFoundry codeplug image", convert: stockToImage },
	{ id: "dm32-stock-to-rfoundry", from: "dm32-stock", to: "openfw-image", status: "ready", name: "Stock DM-32UV codeplug to a RadioFoundry codeplug image (open-firmware layout)", convert: stockToImage },
	{ id: "dm32-stock-to-yaml", from: "dm32-stock", to: "yaml", status: "ready", name: "Stock DM-32UV codeplug to qdmr YAML (through the RadioFoundry layout)", convert: stockToYaml },
	{ id: "dfuse-to-rfoundry", from: "dfuse", to: "openfw-image", status: "planned", name: "qdmr binary codeplug to a RadioFoundry codeplug" },
	{
		id: "yaml-to-rfoundry", from: "yaml", to: "openfw-image", status: "ready",
		name: "qdmr YAML to a RadioFoundry codeplug image (open-firmware layout)",
		async convert(bytes, name) {
			// the codeplug modules load only when a conversion runs
			const { importQdmr } = await import("../codeplug/qdmr.js");
			const { empty, encode } = await import("../codeplug/model.js");
			const m = empty();
			try {
				importQdmr(m, new TextDecoder().decode(bytes));
			} catch (e) {
				throw e.code === "not_qdmr" ? fail("not_qdmr", "this file is not a qdmr codeplug")
					: fail("bad_yaml", `this file is not valid YAML (${e.params?.error || e.message})`, { error: e.params?.error || e.message });
			}
			return { name: `${base(name)}.bin`, data: encode(m).bytes.slice(0, CODEPLUG_SPAN) };
		},
	},
	{
		id: "rfoundry-to-yaml", from: "openfw-image", to: "yaml", status: "ready",
		name: "RadioFoundry codeplug image to qdmr YAML",
		async convert(bytes, name, radios) {
			return { name: `${base(name)}.yaml`, data: await toYaml(await open(bytes, radios)) };
		},
	},
];

// The file as the Codeplug Editor opens it: {kind: "image" | "converted", image, board, ...}. By its bytes alone: its
// name's extension would make a dump named .txt a text file. The codeplug modules load only when a conversion runs
async function open(bytes, radios) {
	const { openFile, FileError } = await import("../codeplug/open.js");
	const f = await openFile("", bytes, { radios }).catch((e) => {
		if (!(e instanceof FileError)) throw e;
		if (e.code === "no_radio_data") throw noRadioData();
		if (e.code === "backup_no_codeplug") throw e.params?.size >= TFTP_SIZE ? fail("no_codeplug", "this backup has no codeplug where this page looks for one") : fail("no_spi", "this backup has no SPI flash read covering the codeplug");
		if (isZip(bytes)) throw notBackup();
		throw fail("no_stock", "this file holds no stock codeplug this page can read");
	});
	if (f.kind === "csv-set") throw notBackup();
	if (!f.image) throw fail("unknown_layout", "the codeplug in this backup is in a layout this page cannot read");
	return f;
}

async function openStock(bytes, radios) {
	const f = await open(bytes, radios);
	if (f.kind !== "converted") throw fail("no_stock", "this file holds no stock codeplug this page can read");
	return f;
}

// The whole codeplug with its DMR ID database, as the editor saves it
const toImage = (f) => f.image.bytes.slice(0, savedSize(f.image.bytes));

// The codeplug in a backup bundle. keys: with the codeplug's own keys, as the Codeplug Editor saves it (channel-modes.md
// 8); the radio's own settings, which can hold privacy keys, never go in (imageFrom)
async function fromBackup(bytes, radios, keys = false) {
	const f = await open(bytes, radios);
	const { areaUnreadable, dropUnreadable } = await import("../codeplug/open.js");
	const { withoutSecrets } = await import("../codeplug/channelmodes.js");
	const { clearUnused } = await import("../codeplug/unused.js");
	const name = `codeplug-${f.board || "radio"}.bin`;
	if (f.kind === "converted") return { name, data: toImage(f), notes: keys ? ["factory_no_keys"] : [] };	// its keys aren't converted
	const b = f.image.bytes, badArea = areaUnreadable(b);
	withoutSecrets(b, keys);
	if (badArea && !keys) dropUnreadable(b);
	if (f.cut) b.fill(0xFF, AREA1, AREA1 + HEADER);	// a database the backup holds only a part of
	clearUnused(b);	// another firmware's keys can be left there
	return {
		name: keys ? name.replace(/\.bin$/, "-keys.bin") : name, data: toImage(f),
		notes: [...(badArea ? [keys ? "area_as_is" : "area_left_out"] : []), ...(f.cut ? ["ids_left_out"] : [])],
	};
}

async function toYaml(f) {
	const { exportQdmr } = await import("../codeplug/qdmr.js");
	const { decode } = await import("../codeplug/model.js");
	return new TextEncoder().encode(exportQdmr(decode(f.image)).text);
}

async function stockToImage(bytes, name, radios) {
	return { name: `${base(name)}-rfoundry.bin`, data: toImage(await openStock(bytes, radios)) };
}

async function stockToYaml(bytes, name, radios) {
	return { name: `${base(name)}.yaml`, data: await toYaml(await openStock(bytes, radios)) };
}

const base = (name) => String(name || "codeplug").replace(/^.*[\\/]/, "").replace(/\.[^.]+$/, "") || "codeplug";

// The format of a file, or null. radios: radios.json's (convert, above). Without them (they didn't load) it throws
// for a file that takes them
export function detect(bytes, name, radios = null) {
	let held = null;
	const layout = () => {
		if (held === null) {
			if (lacksPlaces(bytes, radios)) throw noRadioData();
			held = locate(bytes, codeplugPlaces(radios || [])).layout;
			// shorter than a RadioFoundry codeplug: only a TYT-family one, as the opener takes it
			if (bytes.length < TFTP_SIZE && !STOCK[held]) held = "unknown";
			if (held === "blank" && isEmptySave(bytes)) held = "empty";
		}
		return held;
	};
	return FORMATS.find((f) => f.detect(bytes, name, layout)) || null;
}

export function convertersFor(formatId) {
	return CONVERTERS.filter((c) => c.from === formatId);
}
