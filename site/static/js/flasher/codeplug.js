// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug formats and conversions: the framework the Tools page and the flasher share. A format knows how to
// recognize a file; a converter turns one format into another. Converters with status "planned" are listed so users
// see what's coming; only "ready" ones run. Adding a conversion is adding an entry here with a convert() function.

import { openBundle, CODEPLUG_SPAN } from "./backup.js";
import { startsWith } from "./bytes.js";
import { classify } from "../codeplug/detect.js";
import { AREA1, HEADER, extent } from "../codeplug/iddb.js";
import { TFTP_SIZE } from "../codeplug/image.js";
import { STOCK, RDT_MD380, RDT_UV380 } from "../codeplug/stock_tyt.js";
import { DM32_STOCK } from "../codeplug/stock_baofeng.js";

// A stock TYT-family codeplug in a dump or memory image (docs/spec/codeplug-stock-tyt.md): its family, or null
const stockLayout = (b) => {
	const { layout } = classify(b);
	return STOCK[layout] ? layout : null;
};

// A conversion that can't run: code names its message in the catalog (tools.convert.err.<code>, params filled in);
// the English message stays for tests and reports
const fail = (code, message, params = {}) => Object.assign(new Error(message), { code, params });

// name: the English name; the Tools page shows tools.format.<id> (formats) and tools.conv.<id> (converters)
export const FORMATS = [
	{ id: "rfoundry-backup", name: "RadioFoundry backup bundle (.zip)", detect: (b) => startsWith(b, "PK\u0003\u0004") },
	{ id: "tyt-stock", name: "Stock TYT-family codeplug: DM-1701, RT84, MD-UV380/390, MD-380 (SPI flash dump or memory image)", detect: (b) => b.length > 0x40000 && b.length !== RDT_UV380 && !!stockLayout(b) },
	{ id: "dm32-stock", name: "Stock Baofeng DM-32UV codeplug (data flash read)", detect: (b) => b.length >= 0xC9000 && classify(b).layout === DM32_STOCK },
	{ id: "openfw-image", name: "Codeplug image in the open-firmware layout (SPI flash dump)", detect: (b) => b.length === CODEPLUG_SPAN || b.length === 0x1000000 || (b.length > CODEPLUG_SPAN && (classify(b).layout === "openfw" || extent(b) === b.length)) },
	{ id: "tyt-rdt", name: "TYT MD-380 CPS codeplug (.rdt)", detect: (b) => b.length === RDT_MD380 },
	{ id: "tyt-uv380-rdt", name: "TYT MD-UV380 family CPS codeplug (.rdt)", detect: (b) => b.length === RDT_UV380 },
	{ id: "tyt-raw", name: "TYT MD-380 codeplug memory image (256 KB)", detect: (b) => b.length === 262144 },
	{ id: "dfuse", name: "DfuSe file (qdmr binary codeplug)", detect: (b) => startsWith(b, "DfuSe") },
	{ id: "yaml", name: "qdmr YAML codeplug", detect: (b, name) => /\.ya?ml$/i.test(name || "") },
	{ id: "stock-firmware", name: "Stock firmware file (not a codeplug)", detect: (b) => startsWith(b, "OutSecurityBin") },
];

export const CONVERTERS = [
	{
		id: "backup-to-image", from: "rfoundry-backup", to: "openfw-image", status: "ready",
		name: "Codeplug image from a backup bundle, without encryption keys (the open-firmware layout)",
		convert: (bytes) => fromBackup(bytes),
	},
	{
		id: "backup-to-image-keys", from: "rfoundry-backup", to: "openfw-image", status: "ready",
		name: "Codeplug image from a backup bundle, with the codeplug's encryption keys, which anyone with the file can read (the open-firmware layout)",
		convert: (bytes) => fromBackup(bytes, true),
	},
	{
		id: "stock-to-rfoundry", from: "tyt-stock", to: "openfw-image", status: "ready",
		name: "Stock codeplug to a RadioFoundry codeplug image (open-firmware layout)",
		async convert(bytes, name) {
			return { name: `${base(name)}-rfoundry.bin`, data: await fromStock(bytes, stockLayout(bytes)) };
		},
	},
	{
		id: "stock-to-yaml", from: "tyt-stock", to: "yaml", status: "ready",
		name: "Stock codeplug to qdmr YAML (through the RadioFoundry layout)",
		async convert(bytes, name) {
			const { exportQdmr } = await import("../codeplug/qdmr.js");
			const { decode, CodeplugImage } = await codeplugModules();
			const data = await fromStock(bytes, stockLayout(bytes));
			const { text } = exportQdmr(decode(CodeplugImage.from(data)));
			return { name: `${base(name)}.yaml`, data: new TextEncoder().encode(text) };
		},
	},
	{
		id: "rdt-to-rfoundry", from: "tyt-rdt", to: "openfw-image", status: "ready", name: "TYT MD-380 CPS file to a RadioFoundry codeplug image",
		async convert(bytes, name) {
			return { name: `${base(name)}-rfoundry.bin`, data: await fromStock(bytes, "tyt-md380") };
		},
	},
	{
		id: "raw-to-rfoundry", from: "tyt-raw", to: "openfw-image", status: "ready", name: "TYT MD-380 memory image to a RadioFoundry codeplug image",
		async convert(bytes, name) {
			return { name: `${base(name)}-rfoundry.bin`, data: await fromStock(bytes, "tyt-md380") };
		},
	},
	{
		id: "dm32-stock-to-rfoundry", from: "dm32-stock", to: "openfw-image", status: "ready",
		name: "Stock DM-32UV codeplug to a RadioFoundry codeplug image (open-firmware layout)",
		async convert(bytes, name) {
			return { name: `${base(name)}-rfoundry.bin`, data: await fromDm32(bytes) };
		},
	},
	{
		id: "dm32-stock-to-yaml", from: "dm32-stock", to: "yaml", status: "ready",
		name: "Stock DM-32UV codeplug to qdmr YAML (through the RadioFoundry layout)",
		async convert(bytes, name) {
			const { exportQdmr } = await import("../codeplug/qdmr.js");
			const { decode, CodeplugImage } = await codeplugModules();
			const { text } = exportQdmr(decode(CodeplugImage.from(await fromDm32(bytes))));
			return { name: `${base(name)}.yaml`, data: new TextEncoder().encode(text) };
		},
	},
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
		async convert(bytes, name) {
			const { exportQdmr } = await import("../codeplug/qdmr.js");
			const { decode } = await import("../codeplug/model.js");
			const { CodeplugImage } = await import("../codeplug/image.js");
			const { text } = exportQdmr(decode(CodeplugImage.from(bytes.subarray(0, CODEPLUG_SPAN))));
			return { name: `${base(name)}.yaml`, data: new TextEncoder().encode(text) };
		},
	},
];

// The codeplug in a backup bundle. keys: with the codeplug's own keys, as the Codeplug Editor saves it (channel-modes.md
// 8); the radio's own settings, which can hold privacy keys, never go in
async function fromBackup(bytes, keys = false) {
	const { meta, parts } = await openBundle(bytes);
	const name = `codeplug-${meta.radio.board}.bin`;
	const spi = parts.get("spi-flash");
	const notes = keys ? ["factory_no_keys"] : [];	// a factory codeplug's aren't converted
	// an HR_C7000 radio's backup taken before RadioFoundry was installed: its data flash holds the factory codeplug
	const data = parts.get("c7000-data") || parts.get("c7000-data-start");
	if (!spi && data && meta.firmware_now?.kind !== "rfoundry" && classify(data.data).layout === DM32_STOCK) {
		return { name, data: await fromDm32(data.data), notes };
	}
	// a radio with a smaller memory chip gives a shorter read: enough when it covers the codeplug's regions
	if (!spi || spi.data.length < TFTP_SIZE) throw fail("no_spi", "this backup has no SPI flash read covering the codeplug");
	const { layout } = classify(spi.data);
	// a backup taken right after RadioFoundry was installed still holds the factory codeplug
	if (STOCK[layout]) return { name, data: await fromStock(spi.data, layout), notes };
	if (layout === "unknown") throw fail("unknown_layout", "the codeplug in this backup is in a layout this page cannot read");
	const { imageFrom, areaUnreadable, dropUnreadable, saveBytes } = await import("../editor/files.js");
	const { clearUnused } = await import("../codeplug/unused.js");
	const { withoutSecrets } = await import("../codeplug/channelmodes.js");
	const image = imageFrom(spi.data);
	const badArea = areaUnreadable(image.bytes), cut = extent(spi.data) > spi.data.length;
	// none at address 0, where a radio with its codeplug elsewhere can keep its own settings
	const { decodeArea } = await import("../codeplug/kv.js");
	if (layout === "blank" && decodeArea(image.bytes).state !== "newer" && !await holdsAny(image)) throw fail("no_codeplug", "this backup has no codeplug where this page looks for one");
	withoutSecrets(image.bytes, keys);
	if (badArea && !keys) dropUnreadable(image.bytes);
	if (cut) image.bytes.fill(0xFF, AREA1, AREA1 + HEADER);	// a database the backup holds only a part of
	clearUnused(image.bytes);	// another firmware's keys can be left there
	return {
		name: keys ? name.replace(/\.bin$/, "-keys.bin") : name, data: saveBytes(image).slice(),	// with its whole DMR ID database
		notes: [...(badArea ? [keys ? "area_as_is" : "area_left_out"] : []), ...(cut ? ["ids_left_out"] : [])],
	};
}

// Whether an image has anything of a codeplug, also with no channel or contact
async function holdsAny(image) {
	const { decode, CodeplugImage } = await codeplugModules();
	const all = (i) => JSON.stringify({ ...decode(i), base: null, opened: null });
	return all(image) !== all(CodeplugImage.from(new Uint8Array(CODEPLUG_SPAN).fill(0xFF)));
}

async function codeplugModules() {
	const { empty, encode, decode } = await import("../codeplug/model.js");
	const { importStock, detectStock } = await import("../codeplug/stock_tyt.js");
	const { CodeplugImage } = await import("../codeplug/image.js");
	return { empty, encode, decode, importStock, detectStock, CodeplugImage };
}

// An open-firmware codeplug image converted from a stock one
async function fromStock(bytes, layout) {
	const { empty, encode, importStock, detectStock } = await codeplugModules();
	if (!layout || detectStock(bytes) !== layout) throw fail("no_stock", "this file holds no stock codeplug this page can read");
	const m = empty();
	importStock(m, bytes, layout);
	return encode(m).bytes.slice(0, CODEPLUG_SPAN);
}

// An open-firmware codeplug image converted from a stock DM-32UV one
async function fromDm32(bytes) {
	const { empty, encode } = await codeplugModules();
	const { detectStock, importStock } = await import("../codeplug/stock_baofeng.js");
	if (detectStock(bytes) !== DM32_STOCK) throw fail("no_stock", "this file holds no stock codeplug this page can read");
	const m = empty();
	importStock(m, bytes);
	return encode(m).bytes.slice(0, CODEPLUG_SPAN);
}

const base = (name) => String(name || "codeplug").replace(/^.*[\\/]/, "").replace(/\.[^.]+$/, "") || "codeplug";

export function detect(bytes, name) {
	return FORMATS.find((f) => f.detect(bytes, name)) || null;
}

export function convertersFor(formatId) {
	return CONVERTERS.filter((c) => c.from === formatId);
}
