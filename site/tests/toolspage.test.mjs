// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Tools page (tools.js) and the registry's loading (codeplug/registry.js), against a small stand-in for the DOM.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { importQdmr } from "../static/js/codeplug/qdmr.js";
import { MODE_KEY } from "../static/js/codeplug/channelmodes.js";
import { decodeArea, putArea } from "../static/js/codeplug/kv.js";
import { empty, encode, newChannel } from "../static/js/codeplug/model.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const REGISTRY = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8"));
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
const en = JSON.parse(strings);

class El {
	constructor() {
		this.children = [];
		this.listeners = {};
		this.text = "";
	}
	append(...c) { this.children.push(...c); }
	replaceChildren(...c) { this.children = c; }
	addEventListener(ev, f) { this.listeners[ev] = f; }
	set textContent(v) { this.text = v; }
	get textContent() { return this.text + this.children.map((c) => c.textContent).join(" "); }
}
const input = new El(), out = new El();
globalThis.document = {
	createElement: () => new El(),
	getElementById: (id) => ({ i18n: { textContent: strings }, "convert-file": input, "convert-result": out })[id] || null,
	body: { dataset: { root: "../" } },
};
// what data/radios.json answers: "ok", "404" or "offline"
let answer = "offline";
const asked = [];
globalThis.fetch = async (url) => {
	asked.push(url);
	if (answer === "offline") throw new TypeError("Failed to fetch");
	return { ok: answer === "ok", json: async () => REGISTRY };
};
await import("../static/js/tools.js");
const { loadRadios } = await import("../static/js/codeplug/registry.js");

const file = (name, bytes, wait = null) => ({ name, arrayBuffer: async () => (await wait, bytes.slice().buffer) });
const pick = (f) => {
	input.files = [f];
	return input.listeners.change();
};
const codeplug = () => {
	const m = empty();
	m.channels.push({ ...newChannel(m), number: 1, name: "Made Up" });
	return encode(m).bytes;
};
const elsewhere = REGISTRY.radios.find((r) => r.codeplug?.base > 0 && r.backup.spi_size > 0);
const dump = () => {
	const d = new Uint8Array(elsewhere.backup.spi_size).fill(0xFF);
	d.set(codeplug().subarray(0, elsewhere.codeplug.end - elsewhere.codeplug.base), elsewhere.codeplug.base);
	return d;
};

// in this order: the registry is loaded once, and a failed load is tried again
test("without the radio data a dump gets a message, and a saved codeplug still converts", async () => {
	for (answer of ["offline", "404"]) {
		await pick(file("dump.bin", dump()));
		assert.equal(out.textContent, en["tools.convert.err.no_radio_data"], answer);
		await pick(file("codeplug.bin", codeplug()));
		assert.ok(out.textContent.includes(en["tools.conv.rfoundry-to-yaml"]), answer);
	}
	assert.equal(await loadRadios("../"), null);
});

test("once the radio data loads, the same dump converts, and it is loaded once", async () => {
	answer = "ok";
	await pick(file("dump.bin", dump()));
	assert.ok(out.textContent.includes(en["tools.conv.rfoundry-to-yaml"]));
	const n = asked.length;
	assert.equal((await loadRadios("../")).length, REGISTRY.radios.length);
	assert.equal(asked.length, n);
	assert.ok(asked.every((u) => u === "../data/radios.json"));
});

test("a slow file never replaces the result of one picked after it", async () => {
	let done;
	const slow = pick(file("slow.bin", new Uint8Array(0x200000), new Promise((r) => { done = r; })));
	assert.equal(out.textContent, "", "the last file's result is gone while this one is read");
	await pick(file("codeplug.bin", codeplug()));
	const shown = out.textContent;
	done();
	await slow;
	assert.equal(out.textContent, shown);
	assert.ok(shown.includes(en["tools.conv.rfoundry-to-yaml"]));
});

test("the same file can be chosen again: the choice is cleared when the file dialog opens, and the last pick counts", async () => {
	input.value = "codeplug.bin";
	input.listeners.click();
	assert.equal(input.value, "");
	let done;
	const f = { name: "codeplug.bin", reads: 0, arrayBuffer: async () => (f.reads++ ? codeplug() : (await new Promise((r) => { done = r; }), new Uint8Array(16))).slice().buffer };
	const first = pick(f);
	await pick(f);
	const shown = out.textContent;
	done();
	await first;
	assert.equal(out.textContent, shown);
	assert.ok(shown.includes(en["tools.conv.rfoundry-to-yaml"]));
});

test("both conversion directions explain conflicting P25 NACs and show the values", async () => {
	const yaml = readFileSync(new URL("../../docs/examples/ham-p25-trunked.yaml", import.meta.url), "utf8");
	const m = empty();
	importQdmr(m, yaml);
	const { bytes } = encode(m), { entries } = decodeArea(bytes);
	// Site NAC 293, legacy control channel override 000.
	const ctl = entries.find((e) => e.key === MODE_KEY.entry + 1);
	ctl.value = Uint8Array.of(...ctl.value, 0, 0x80);
	putArea(bytes, entries);
	const old = yaml.replace("control: true,", "control: true, nac: 0x000,");
	for (const f of [file("old.yaml", new TextEncoder().encode(old)), file("old.bin", bytes)]) {
		await pick(f);
		const li = out.children.at(-1).children[0];
		await li.children[0].listeners.click();
		assert.equal(li.children.at(-1).textContent,
			en["editor.problem.p25_nac_conflict"].replace("{site}", "0").replace("{values}", "293, 000"), f.name);
	}
});
