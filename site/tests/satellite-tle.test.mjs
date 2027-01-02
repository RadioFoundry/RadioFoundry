// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

import { buildTleBundle, catalogField, catalogNumber, DEFAULT_SELECTED_IDS, filterFmSatellites,
	MAX_SELECTED_PROFILES, parseTleCatalog, parseTleFile, SATELLITES } from "../static/js/satellite-tle.js";

const SAMPLE = `ISS (ZARYA)\n1 25544U 98067A   26317.20662175  .00008559  00000+0  16132-3 0  9990\n2 25544  51.6325 282.6584 0007349  20.2588 339.8690 15.49346920594859\nSO-50\n1 27607U 02058C   26316.49281663  .00001582  00000+0  20311-3 0  9999\n2 27607  64.5539  30.0380 0068124 235.0518 124.4178 14.83333417286454\nAO-91\n1 43017U 17073E   26317.60524444  .00008151  00000+0  33970-3 0  9990\n2 43017  97.4443 181.7665 0144887 171.0350 189.3523 15.14807395487992\n`;

test("site satellite profiles match the firmware frequency table", async () => {
	const source = await readFile(new URL("../../core/satellite/frequency.c", import.meta.url), "utf8");
	const firmware = [...source.matchAll(/\{\s*(\d+)u,\s*"[^"]+",\s*(\d+)u,\s*(\d+)u,\s*(\d+)u\s*\}/g)]
		.map((m) => m.slice(1).map(Number));
	assert.deepEqual(SATELLITES.map(({ id, rxHz, txHz, toneHz }) => [id, rxHz, txHz, toneHz]), firmware);
	assert.deepEqual(DEFAULT_SELECTED_IDS, [25544, 27607, 43017]);
});

test("only known FM satellites are included in the selectable catalog", () => {
	const records = [...SATELLITES.map(({ id, name }) => ({ catalog_id: id, name })),
		{ catalog_id: 99001, name: "Non-FM test object" }];
	assert.deepEqual(filterFmSatellites(records).map(({ catalog_id }) => catalog_id), SATELLITES.map(({ id }) => id));
});

test("AMSAT proxy requests and serves uncached bulletins", async () => {
	const source = await readFile(new URL("../../functions/api/amsat-tle.js", import.meta.url), "utf8");
	const { onRequestGet } = await import(`data:text/javascript;base64,${Buffer.from(source).toString("base64")}`);
	const oldFetch = globalThis.fetch;
	try {
		globalThis.fetch = async (url, options) => {
			assert.equal(url, "https://www.amsat.org/tle/daily-bulletin.txt");
			assert.equal(options.cache, "no-store");
			return new Response(SAMPLE);
		};
		const response = await onRequestGet();
		assert.equal(response.headers.get("cache-control"), "no-store");
		assert.equal(await response.text(), SAMPLE);
		globalThis.fetch = async () => new Response("", { status: 503 });
		assert.equal((await onRequestGet()).status, 502);
	} finally {
		globalThis.fetch = oldFetch;
	}
});

test("the page refreshes AMSAT before export and retains checked satellites through search", async () => {
	class Element {
		constructor() { this.children = []; this.listeners = {}; this.value = ""; this.dataset = {}; }
		addEventListener(type, handler) { this.listeners[type] = handler; }
		async fire(type) { return this.listeners[type]?.({ target: this }); }
		append(...children) { this.children.push(...children); }
		replaceChildren(...children) { this.children = children; }
		querySelectorAll(selector) {
			const descendants = this.children.flatMap((child) => [child, ...child.querySelectorAll("*")]);
			return selector === "*" ? descendants : descendants.filter((child) =>
				child.type === "checkbox" && (selector !== "input:checked" || child.checked));
		}
		click() {}
	}
	const ids = ["satellite-tle-file", "tle-amsat", "satellite-tle-options", "satellite-tle-build",
		"satellite-tle-push", "satellite-tle-status", "tle-provider", "satellite-tle-search"];
	const elements = Object.fromEntries(ids.map((id) => [id, new Element()]));
	const strings = await readFile(new URL("../i18n/en.json", import.meta.url), "utf8");
	const oldDocument = globalThis.document, oldFetch = globalThis.fetch;
	const oldCreate = URL.createObjectURL, oldRevoke = URL.revokeObjectURL, oldTimeout = globalThis.setTimeout;
	const navigatorDescriptor = Object.getOwnPropertyDescriptor(globalThis, "navigator");
	const downloads = [], requests = [];
	let linkModule, savedLink;
	let responseText;
	const catalogAt = (daysAgo) => {
		const date = new Date(Date.now() - daysAgo * 86400000);
		const day = Math.floor((Date.UTC(date.getUTCFullYear(), date.getUTCMonth(), date.getUTCDate()) -
			Date.UTC(date.getUTCFullYear(), 0, 1)) / 86400000) + 1;
		const epoch = `${String(date.getUTCFullYear() % 100).padStart(2, "0")}${String(day).padStart(3, "0")}.00000000`;
		return SAMPLE.split("\n").map((line) => {
			if (!line.startsWith("1 ")) return line;
			const body = line.slice(0, 18) + epoch + line.slice(32, 68);
			const sum = [...body].reduce((total, char) =>
				total + (char >= "0" && char <= "9" ? Number(char) : char === "-" ? 1 : 0), 0);
			return body + sum % 10;
		}).join("\n");
	};
	try {
		globalThis.document = {
			getElementById: (id) => id === "i18n" ? { textContent: strings } : elements[id] || null,
			createElement: () => new Element(),
		};
		globalThis.fetch = async (url, options) => {
			requests.push({ url, options });
			return new Response(responseText);
		};
		URL.createObjectURL = (blob) => { downloads.push(blob); return "blob:test"; };
		URL.revokeObjectURL = () => {};
		globalThis.setTimeout = (fn) => { fn(); return 0; };
		await import("../static/js/tletool.js");
		responseText = catalogAt(8);
		const fetchCatalog = globalThis.fetch;
		let resolveFetch;
		globalThis.fetch = (...args) => new Promise((resolve) => {
			resolveFetch = async () => resolve(await fetchCatalog(...args));
		});
		const loading = elements["tle-amsat"].fire("click");
		assert.ok(elements["satellite-tle-build"].disabled && elements["satellite-tle-push"].disabled &&
			elements["satellite-tle-file"].disabled);
		await resolveFetch();
		await loading;
		globalThis.fetch = fetchCatalog;
		elements["satellite-tle-search"].value = "ISS";
		await elements["satellite-tle-search"].fire("input");
		responseText = catalogAt(0);
		await elements["satellite-tle-build"].fire("click");
		const bundle = JSON.parse(await downloads[0].text());
		assert.deepEqual(bundle.profile_ids, [25544, 27607, 43017]);
		assert.equal(bundle.records[0].line1, parseTleCatalog(responseText)[0].line1);
		assert.equal(requests.length, 2);
		assert.ok(requests.every(({ options }) => options.cache === "no-store"));

		responseText = catalogAt(0).split("AO-91\n")[0];
		await elements["satellite-tle-build"].fire("click");
		assert.equal(downloads.length, 1);
		assert.match(elements["satellite-tle-status"].textContent, /missing selected IDs: 43017/);

		elements["satellite-tle-search"].value = "";
		await elements["satellite-tle-search"].fire("input");
		for (const checkbox of elements["satellite-tle-options"].querySelectorAll("input")) {
			if (checkbox.value !== "25544") {
				checkbox.checked = false;
				await checkbox.fire("change");
			}
		}
		linkModule = await import("../static/js/flasher/link.js");
		savedLink = { open: linkModule.SerialStream.open, version: linkModule.Link.prototype.version,
			chip: linkModule.Link.prototype.chip, request: linkModule.Link.prototype.request };
		let opened = 0, transferred = [];
		Object.defineProperty(globalThis, "navigator", { configurable: true, value: {
			serial: { requestPort: async () => ({}) },
		} });
		linkModule.SerialStream.open = async () => { opened++; return { close: async () => {} }; };
		linkModule.Link.prototype.version = async () => ({ board: "test" });
		linkModule.Link.prototype.chip = async () => null;
		linkModule.Link.prototype.request = async (command, payload) => {
			if (command === 0x09) {
				const text = new TextEncoder().encode("section=board\nboard.bands=136000000-174000000,400000000-480000000\n");
				const reply = new Uint8Array(5 + text.length);
				reply[4] = 1;
				reply.set(text, 5);
				return reply;
			}
			switch (payload[0]) {
			case 0: return new Uint8Array([7, 10, 0, 1, 0]);
			case 9: return new Uint8Array([1, 0]);
			case 3: {
				transferred.push(...payload.slice(5));
				return new Uint8Array([transferred.length & 255, transferred.length >> 8]);
			}
			case 12: case 4: return new Uint8Array(0);
			case 1: {
				const reply = new Uint8Array(9), view = new DataView(reply.buffer);
				reply[0] = 1;
				view.setUint32(1, 25544, true);
				const date = new Date();
				view.setUint32(5, Date.UTC(date.getUTCFullYear(), date.getUTCMonth(), date.getUTCDate()) / 1000, true);
				return reply;
			}
			case 11: {
				const reply = new Uint8Array(15), view = new DataView(reply.buffer);
				reply[0] = 1;
				view.setUint32(1, 25544, true);
				view.setUint32(5, 437800000, true);
				view.setUint32(9, 145990000, true);
				view.setUint16(13, 670, true);
				return reply;
			}
			default: throw new Error(`unexpected operation ${payload[0]}`);
			}
		};
		responseText = catalogAt(0);
		await elements["satellite-tle-push"].fire("click");
		assert.equal(opened, 1);
		assert.match(elements["satellite-tle-status"].textContent, /profiles synced/);
		assert.ok(new TextDecoder().decode(Uint8Array.from(transferred)).includes(parseTleCatalog(responseText)[0].line1));
		assert.equal(requests.length, 4);

		// no port picked: a link that lists every port, for a cable whose USB ID isn't in link.js CABLES
		const status = elements["satellite-tle-status"], asked = [];
		globalThis.navigator.serial.requestPort = async (options) => {
			asked.push(options);
			if (options.filters) throw Object.assign(new Error("No port selected by the user."), { name: "NotFoundError" });
			return {};
		};
		transferred = [];
		status.children = [];
		await elements["satellite-tle-push"].fire("click");
		assert.match(status.textContent, /No radio was selected/);
		assert.equal(status.children.at(-1).textContent, "Show All Serial Ports");
		assert.equal(opened, 1);
		status.children.at(-1).listeners.click({ preventDefault() {} });
		while (!/profiles synced/.test(status.textContent)) await new Promise((resolve) => setImmediate(resolve));
		assert.equal(asked.length, 2);
		assert.deepEqual(asked[1], {});
		assert.equal(opened, 2);
		requests.length = 4;
		globalThis.navigator.serial.requestPort = async () => ({});

		globalThis.fetch = async () => new Response("", { status: 404 });
		await elements["satellite-tle-build"].fire("click");
		assert.equal(downloads.length, 1);
		assert.match(elements["satellite-tle-status"].textContent, /AMSAT API route was not found/);
		await elements["satellite-tle-push"].fire("click");
		assert.equal(opened, 2);
		assert.match(elements["satellite-tle-status"].textContent, /AMSAT API route was not found/);
		const fileText = catalogAt(1);
		elements["satellite-tle-file"].files = [{ size: fileText.length, text: async () => fileText }];
		await elements["satellite-tle-file"].fire("change");
		await elements["satellite-tle-build"].fire("click");
		assert.equal(downloads.length, 2);
		assert.equal(JSON.parse(await downloads[1].text()).records[0].line1, parseTleCatalog(fileText)[0].line1);

		// the page opens a bundle: its satellites, frequencies and provider, whatever was selected before
		const requested = requests.length;
		const open = async (value) => {
			const text = typeof value === "string" ? value : JSON.stringify(value);
			elements["satellite-tle-file"].files = [{ size: text.length, text: async () => text }];
			status.children = [];
			await elements["satellite-tle-file"].fire("change");
		};
		const checked = () => elements["satellite-tle-options"].querySelectorAll("input:checked").map(({ value }) => Number(value));
		const saved = async () => {
			await elements["satellite-tle-build"].fire("click");
			const { fetched_at, ...rest } = JSON.parse(await downloads.at(-1).text());
			return rest;
		};
		const names = parseTleCatalog(fileText);
		const original = buildTleBundle(names, [27607, 43017], { provider: "https://example.org/tle.txt",
			profiles: [{ catalog_id: 27607, rx_hz: 436800000, tx_hz: 145855000, tx_tone_tenths: 744 }] });
		elements["satellite-tle-search"].value = "ISS";
		await open(original);
		assert.deepEqual(checked(), [27607, 43017]);
		assert.match(status.textContent, /Ready to sync 2/);
		// frequencies that aren't the page's own are pointed out, by the page's name for the satellite
		assert.match(status.textContent, /differ from this page's list for: SO-50\. Check them/);
		const own = { catalog_id: 27607, rx_hz: 436795000, tx_hz: 145850000, tx_tone_tenths: 670 };
		const renamed = original.records.map((record) => ({ ...record, name: "<b>OTHER</b>" }));
		for (const change of [{ rx_hz: 436790000 }, { tx_hz: 145855000 }, { tx_tone_tenths: 744 }, {}]) {
			await open({ ...original, records: renamed, profiles: [{ ...own, ...change }, original.profiles[1]] });
			assert.equal(/list for: SO-50\./.test(status.textContent), Object.keys(change).length === 1, JSON.stringify(change));
		}
		await open(original);
		const { fetched_at, ...expected } = original;
		assert.deepEqual(await saved(), expected);
		assert.match(elements["satellite-tle-options"].children[0].children[2].textContent, /436\.800.*145\.855/);

		// the PC tool's older schemas have no frequencies: the page's own are used
		const { profiles, profile_ids, ...plain } = original;
		await open({ ...plain, schema_version: 1 });
		assert.deepEqual((await saved()).profiles[0], { catalog_id: 27607, rx_hz: 436795000, tx_hz: 145850000, tx_tone_tenths: 670 });

		// a satellite without frequencies here is left out, and the page says so
		const [line1, line2] = [names[0].line1, names[0].line2];
		await open({ ...plain, schema_version: 1, records: [...plain.records, { catalog_id: 99001, name: "Other", line1, line2 }] });
		assert.deepEqual(checked(), [27607, 43017]);
		assert.match(status.children.at(-1), /not in this page's list: 1\./);

		// a file that isn't a bundle leaves nothing to push, and the saved frequencies go with the next TLE file
		await open(original);
		assert.equal(elements["satellite-tle-file"].value, "", "the same file can be chosen again");
		await open("{\"channels\": []}");
		assert.match(status.textContent, /not a TLE bundle/);
		assert.ok(elements["satellite-tle-build"].disabled && elements["satellite-tle-push"].disabled);
		const shown = () => elements["satellite-tle-options"].children.map(({ children }) => children[2].textContent).join();
		assert.match(shown(), /436\.795/);
		assert.doesNotMatch(shown(), /436\.800/);
		await open(fileText);
		assert.equal((await saved()).profiles[0].rx_hz, 436795000);
		await open(names.map((r) => `${r.name}\n${r.line1}\n${r.line2}`).join("\n").replace(/$/, `\nOther\n1 99001${line1.slice(7)}\n2 99001${line2.slice(7)}\n`));
		assert.equal(status.children.length, 0, "a TLE file's other satellites aren't worth a message");
		assert.equal(requests.length, requested, "a bundle is used as saved, without a download");

		// a file's TLEs show their age from 14 days on, as on the radio, for the selected satellites only
		const aged = (days) => buildTleBundle(parseTleCatalog(catalogAt(days)), [25544, 27607]);
		await open(aged(13));
		assert.doesNotMatch(status.textContent, /days old/);
		const old = aged(14);
		await open(old);
		assert.match(status.textContent, /Ready to sync 2 .*oldest selected TLE is 14 days old/);
		await open(catalogAt(14));
		assert.match(status.textContent, /14 days old/, "a TLE file too");
		await open({ ...old, records: [aged(1).records[0], old.records[1]] });
		assert.match(status.textContent, /14 days old/);
		const so50 = elements["satellite-tle-options"].querySelectorAll("input").find(({ value }) => value === "27607");
		so50.checked = false;
		await so50.fire("change");
		assert.doesNotMatch(status.textContent, /days old/);

		// nothing can be pushed or saved while a file is read
		let finish;
		elements["satellite-tle-file"].files = [{ size: 9, text: () => new Promise((resolve) => { finish = resolve; }) }];
		const reading = elements["satellite-tle-file"].fire("change");
		assert.ok(["satellite-tle-push", "satellite-tle-build", "tle-amsat", "satellite-tle-file"].every((id) => elements[id].disabled));
		finish(JSON.stringify(original));
		await reading;
		assert.ok(["satellite-tle-push", "satellite-tle-build", "tle-amsat", "satellite-tle-file"].every((id) => !elements[id].disabled));

		// a push sends the bundle's TLE and frequencies
		const iss = buildTleBundle(names, [25544], { profiles: [{ catalog_id: 25544, rx_hz: 437805000, tx_hz: 145995000, tx_tone_tenths: 744 }] });
		await open(iss);
		const sent = [], request = linkModule.Link.prototype.request;
		linkModule.Link.prototype.request = async (command, payload) => {
			sent.push([...payload]);
			const reply = await request(command, payload), view = new DataView(reply.buffer);
			if (command !== 0x09 && payload[0] === 1) view.setUint32(5, view.getUint32(5, true) - 86400, true);
			if (command !== 0x09 && payload[0] === 11) {
				view.setUint32(5, 437805000, true);
				view.setUint32(9, 145995000, true);
				view.setUint16(13, 744, true);
			}
			return reply;
		};
		transferred = [];
		await elements["satellite-tle-push"].fire("click");
		assert.match(status.textContent, /profiles synced/);
		assert.ok(new TextDecoder().decode(Uint8Array.from(transferred)).includes(names[0].line1));
		const hz = (value) => [...new Uint8Array(Uint32Array.of(value).buffer)].join();
		assert.ok(sent.some((payload) => payload.join().includes(`${hz(437805000)},${hz(145995000)},${744 & 255},${744 >> 8}`)));

		// after a bundle, AMSAT brings the page's own frequencies back
		globalThis.fetch = fetchCatalog;
		responseText = catalogAt(0);
		await open(original);
		await elements["tle-amsat"].fire("click");
		assert.equal((await saved()).profiles[0].rx_hz, 436795000);
		responseText = catalogAt(15);
		await elements["tle-amsat"].fire("click");
		await elements["satellite-tle-search"].fire("input");
		assert.match(status.textContent, /Ready to sync/);
		assert.doesNotMatch(status.textContent, /days old/, "the bulletin is the latest there is");
	} finally {
		if (savedLink) {
			linkModule.SerialStream.open = savedLink.open;
			linkModule.Link.prototype.version = savedLink.version;
			linkModule.Link.prototype.chip = savedLink.chip;
			linkModule.Link.prototype.request = savedLink.request;
		}
		if (navigatorDescriptor) Object.defineProperty(globalThis, "navigator", navigatorDescriptor);
		else delete globalThis.navigator;
		globalThis.document = oldDocument;
		globalThis.fetch = oldFetch;
		URL.createObjectURL = oldCreate;
		URL.revokeObjectURL = oldRevoke;
		globalThis.setTimeout = oldTimeout;
	}
});

test("parses a named TLE catalog and builds the selected JSON bundle", () => {
	const catalog = parseTleCatalog(`Daily bulletin\n\n${SAMPLE}`);
	const now = new Date("2026-11-14T00:00:00Z");
	const bundle = buildTleBundle(catalog, [43017, 25544], { now });
	assert.deepEqual(Object.keys(bundle), ["schema_version", "provider", "fetched_at", "profile_ids", "profiles", "records"]);
	assert.equal(bundle.schema_version, 3);
	assert.deepEqual(bundle.profile_ids, [25544, 43017]);
	assert.deepEqual(bundle.profiles.map(({ catalog_id }) => catalog_id), [25544, 43017]);
	assert.equal(bundle.fetched_at, "2026-11-14T00:00:00Z");
	assert.deepEqual(bundle.records.map((record) => record.catalog_id), [25544, 43017]);
	assert.equal(bundle.records[0].name, "ISS (ZARYA)");
	assert.equal(SATELLITES.find(({ id }) => id === 25544).name, "ISS");
});

test("a bundle file: every schema opens, a damaged one is refused", () => {
	const now = new Date("2026-11-14T00:00:00Z");
	const bundle = buildTleBundle(parseTleCatalog(SAMPLE), [43017, 25544], { now });
	const read = (change) => parseTleFile(JSON.stringify({ ...bundle, ...change }));
	assert.deepEqual(read({}).records, bundle.records);
	assert.deepEqual([...read({}).profiles.values()], bundle.profiles);
	assert.equal(read({ schema_version: 1, profiles: undefined, profile_ids: undefined }).profiles.size, 0);
	assert.equal(read({ schema_version: 2, profiles: undefined }).profiles.size, 0);
	assert.throws(() => read({ schema_version: 1 }), /schema version has none/);
	assert.equal(parseTleFile(`\uFEFF\n${JSON.stringify(bundle, null, 2)}\r\n`).records.length, 2);
	const [a, b] = bundle.records;
	assert.throws(() => read({ schema_version: 4 }), /not a TLE bundle that this page supports/);
	assert.throws(() => read({ records: {} }), /not a TLE bundle/);
	assert.throws(() => read({ provider: undefined }), /not a TLE bundle/);
	for (const provider of ["http://example.org/tle.txt", "https://", "https://me:pw@example.org/", "https://example.org/#x", "tle.txt"])
		assert.throws(() => read({ provider }), /not an HTTPS address/, provider);
	assert.throws(() => read({ records: [] }), /no satellites/);
	assert.throws(() => read({ records: [a, a] }), /duplicate ID 25544/);
	assert.throws(() => read({ records: [a, null] }), /invalid entry/);
	assert.throws(() => read({ records: [a, { ...b, line2: 5 }] }), /invalid entry/);
	assert.throws(() => read({ records: [a, { ...b, catalog_id: "43017" }] }), /invalid entry/);
	assert.throws(() => read({ records: [a] }), /frequencies do not match/);
	assert.throws(() => read({ profiles: undefined }), /frequencies do not match/);
	assert.throws(() => read({ profile_ids: [25544] }), /frequencies do not match/);
	assert.throws(() => read({ profile_ids: undefined }), /frequencies do not match/);
	assert.throws(() => parseTleFile(JSON.stringify(bundle).slice(0, -20)), /not a complete JSON bundle/);
	assert.equal(parseTleFile(SAMPLE).bundle, false);
});

test("the file chooser offers what the page saves", async () => {
	const page = await readFile(new URL("../templates/satellite_tle.html", import.meta.url), "utf8");
	const script = await readFile(new URL("../static/js/tletool.js", import.meta.url), "utf8");
	const extension = /const filename = `[^`]*(\.\w+)`/.exec(script)[1];
	assert.ok(/id="satellite-tle-file" accept="([^"]*)"/.exec(page)[1].split(",").includes(extension), extension);
});

test("rejects malformed, stale, and unselected catalog data", () => {
	const catalog = parseTleCatalog(SAMPLE);
	assert.throws(() => buildTleBundle(catalog, []), /Select at least one satellite/);
	assert.throws(() => buildTleBundle(catalog, [40908]), /missing selected IDs/);
	assert.throws(() => buildTleBundle(catalog, [...SATELLITES.slice(0, MAX_SELECTED_PROFILES + 1).map(({ id }) => id)],
		{ now: new Date("2026-11-14T00:00:00Z") }), /no more than 10/);
	const badChecksum = catalog.map((record) => ({ ...record }));
	badChecksum[0].line1 = badChecksum[0].line1.slice(0, 68) + (badChecksum[0].line1[68] === "0" ? "1" : "0");
	assert.throws(() => buildTleBundle(badChecksum, [25544], { now: new Date("2026-11-14T00:00:00Z") }), /checksum/);
	assert.throws(() => buildTleBundle(catalog, [25544], { now: new Date("2027-01-01T00:00:00Z") }), /30-day age limit/);
	assert.throws(() => parseTleCatalog("Name\n1 25544\n"), /incomplete TLE pair/);
});

// #1158: past 99999 a letter stands for the first two digits (A = 10 .. Z = 33, without I and O)
test("reads and writes Alpha-5 catalog numbers", () => {
	for (const [field, id] of [["25544", 25544], ["A1101", 101101], ["J0000", 180000], ["Z9999", 339999]]) {
		assert.equal(catalogNumber(field), id);
		assert.equal(catalogField(id), field);
	}
	for (const field of ["I1101", "O1101", "a1101", "AA101", "A110", ""]) assert.equal(catalogNumber(field), null);
	const withChecksum = (body) => {
		let sum = 0;
		for (const ch of body.slice(0, 68)) sum += /[0-9]/.test(ch) ? Number(ch) : ch === "-" ? 1 : 0;
		return body.slice(0, 68) + (sum % 10);
	};
	const line1 = withChecksum("1 A1101U 26001A   26317.20662175  .00008559  00000+0  16132-3 0  999");
	const line2 = withChecksum("2 A1101  51.6325 282.6584 0007349  20.2588 339.8690 15.4934692059485");
	const catalog = parseTleCatalog(`New satellite\n${line1}\n${line2}\n`);
	assert.equal(catalog[0].catalog_id, 101101);
	// an object without a number yet doesn't cost the rest of the file
	const unnumbered = [line1, line2].map((line) => withChecksum(line.replace("A1101", "00000"))).join("\n");
	assert.deepEqual(parseTleCatalog(`Unnumbered\n${unnumbered}\nNew satellite\n${line1}\n${line2}\n`).map((r) => r.catalog_id), [0, 101101]);
	const profile = { catalog_id: 101101, rx_hz: 145900000, tx_hz: 435100000, tx_tone_tenths: 885 };
	const bundle = buildTleBundle(catalog, [101101], { now: new Date("2026-11-14T00:00:00Z"), profiles: [profile] });
	assert.deepEqual(bundle.records.map(({ catalog_id }) => catalog_id), [101101]);
	assert.throws(() => buildTleBundle([{ ...catalog[0], catalog_id: 101102 }], [101102],
		{ now: new Date("2026-11-14T00:00:00Z"), profiles: [{ ...profile, catalog_id: 101102 }] }), /catalog IDs do not match/);
});

test("accepts bulletin satellites with manually supplied frequency profiles", () => {
	const customText = `Manual satellite\n1 99001U 26001A   26317.20662175  .00008559  00000+0  16132-3 0  9998\n2 99001  51.6325 282.6584 0007349  20.2588 339.8690 15.49346920594858\n`;
	const catalog = parseTleCatalog(customText);
	const profile = { catalog_id: 99001, rx_hz: 145900000, tx_hz: 435100000, tx_tone_tenths: 885 };
	const bundle = buildTleBundle(catalog, [99001], {
		now: new Date("2026-11-14T00:00:00Z"), profiles: [profile],
	});
	assert.deepEqual(bundle.profiles, [profile]);
	// The test's own date: on the clock, the TLE ages past the 30-day limit and that check fires first
	const now = new Date("2026-11-14T00:00:00Z");
	assert.throws(() => buildTleBundle(catalog, [99001], { now, profiles: [] }), /enter valid RX/);
	assert.throws(() => buildTleBundle(catalog, [99001], {
		now, profiles: [{ ...profile, tx_hz: 1000000000 }],
	}), /enter valid RX/);
});