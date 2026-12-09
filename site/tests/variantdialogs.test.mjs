// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The variant dialogs (variantdialogs.js) against a small stand-in for the DOM: a variant with a confirm is installed
// only once the box is ticked and Install pressed, once per page; "How do I identify my hardware version?" lists every
// variant's identify line and runs the step's Auto-detect. Every radio's confirm in radios.json is checked for shape.
// Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.open = false;
		this.dataset = {};
		this.style = {};
	}
	append(...cs) { for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) }); }
	showModal() { this.open = true; }
	close() { this.open = false; for (const f of this.listeners.close || []) f({}); }
	remove() { document.body.children = document.body.children.filter((c) => c !== this); }
	setAttribute(k, v) { this.attrs[k] = v; if (k === "disabled") this.disabled = true; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	fire(ev) { for (const f of this.listeners[ev] || []) f({ preventDefault() {} }); }
	click() { if (!this.disabled) this.fire("click"); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	all(tag) { return this.children.filter((c) => c instanceof El).flatMap((c) => [...(c.tagName === tag ? [c] : []), ...c.all(tag)]); }
}
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: new El("body"),
	getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };

const { acceptVariant, identifyLink } = await import("../static/js/flasher/variantdialogs.js");
const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const radios = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8")).radios;

const variant = (code, confirm) => ({ code, name: `Radio ${code}`, level: "bring-up", runs: { board: "x" }, notice: "n", confirm });
const C = { title: "Beta firmware", points: ["one", "two"], ack: "I understand." };
const dialog = () => document.body.children.find((c) => c.tagName === "DIALOG");
const buttons = (d) => d.all("BUTTON");

test("confirm: a variant without one installs at once", async () => {
	assert.equal(await acceptVariant({ kind: "dev", code: "A", variant: variant("A") }), true);
	assert.equal(await acceptVariant(null), true);
	assert.equal(dialog(), undefined);
});

test("confirm: Install stays off until the box is ticked; Cancel stays on the step", async () => {
	const vd = { kind: "dev", code: "B", variant: variant("B", C) };
	const asked = acceptVariant(vd);
	const d = dialog();
	assert.ok(d?.open);
	assert.match(d.textContent, /Beta firmware/);
	assert.match(d.textContent, /one.*two/s);
	const [cancel, go] = buttons(d);
	go.click();
	assert.ok(dialog(), "Install does nothing before the box is ticked");
	cancel.click();
	assert.equal(await asked, false);
	assert.equal(dialog(), undefined);
});

test("confirm: ticked and accepted installs, and is not asked again for that variant", async () => {
	const vd = { kind: "dev", code: "C", variant: variant("C", C) };
	const asked = acceptVariant(vd);
	const d = dialog();
	const box = d.all("INPUT")[0];
	box.checked = true;
	box.fire("change");
	buttons(d)[1].click();
	assert.equal(await asked, true);
	assert.equal(await acceptVariant(vd), true);
	assert.equal(dialog(), undefined, "asked once per page load");
});

test("identify: every variant's line, and the step's Auto-detect from the dialog", () => {
	assert.equal(identifyLink({ variants: [] }), null);
	let ran = 0;
	const go = new El("button");
	go.addEventListener("click", () => ran++);
	const radio = { id: "r", variant_check: "Read the Version screen.",
		variants: [{ ...variant("GD"), identify: "Shows GD_Ver." }, variant("AT")] };
	const link = identifyLink(radio, { go });
	link.all("A")[0].click();
	const d = dialog();
	assert.match(d.textContent, /Read the Version screen\./);
	assert.match(d.textContent, /GD: Radio GD.*Shows GD_Ver\./s);
	assert.match(d.textContent, /AT: Radio AT.*See the version check above/s);
	const detect = buttons(d).find((b) => /Auto-Detect/.test(b.textContent));
	detect.click();
	assert.equal(ran, 1);
	assert.equal(dialog(), undefined, "closed so the step shows what the probe found");
});

test("radios.json: every confirm has a title, points and an ack; a variant that names one runs an image", () => {
	const all = radios.flatMap((r) => (r.variants || []).map((v) => [r.id, v]));
	for (const [id, v] of all.filter(([, v]) => v.confirm)) {
		assert.ok(v.confirm.title && v.confirm.ack && v.confirm.points.length, `${id} ${v.code}`);
		assert.ok(v.runs && !v.blocked, `${id} ${v.code}`);
	}
});
