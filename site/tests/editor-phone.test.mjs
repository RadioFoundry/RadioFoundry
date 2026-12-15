// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor's phone layout against a small stand-in for the DOM: the table as a list (grid.js compact),
// where a tap opens a row and a long press selects it; a record with no form of its own opened in a form built from
// its columns (views.js rowFields); and a zone's members chosen from one checklist (membersDialog compact). Run with
// site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

// ---- just enough DOM for dom.js h() and svg(), the grid and the dialogs
class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.hidden = false;
		this.disabled = false;
		this.checked = false;
		this.value = "";
		this.selectedIndex = -1;
		this.dataset = {};
	}
	append(...cs) { for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) }); }
	replaceChildren(...cs) { this.children = []; this.append(...cs); }
	setAttribute(k, v) {
		this.attrs[k] = v;
		if (k === "value") this.value = v;
		if (k === "id") this.id = v;
	}
	getAttribute(k) { return this.attrs[k] ?? null; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	dispatch(ev) { for (const f of this.listeners[ev] || []) f({ target: this, preventDefault() {} }); }
	click() { if (!this.disabled) this.dispatch("click"); }
	showModal() { this.open = true; }
	close() { this.open = false; this.dispatch("close"); }
	remove() { document.body.children = document.body.children.filter((c) => c !== this); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	// the first element below this one for which pick() holds
	find(pick) {
		for (const c of this.children) {
			if (!(c instanceof El)) continue;
			if (pick(c)) return c;
			const deeper = c.find(pick);
			if (deeper) return deeper;
		}
		return null;
	}
}
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), createElementNS: (ns, t) => new El(t), body: new El("body"),
	hasFocus: () => false, getElementById: () => null };

const { Grid } = await import("../static/js/editor/grid.js");
const { columns, rowFields, formDialog, membersDialog } = await import("../static/js/editor/views.js");
const { empty, newChannel, newContact, numberAll } = await import("../static/js/codeplug/model.js");

const t = (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const all = (root, pick) => {
	const out = [];
	const walk = (e) => {
		for (const c of e.children) {
			if (!(c instanceof El)) continue;
			if (pick(c)) out.push(c);
			walk(c);
		}
	};
	walk(root);
	return out;
};
const cls = (name) => (e) => String(e.className).split(" ").includes(name);

function channels() {
	const m = empty();
	m.channels.push(newChannel({ name: "SIMPLEX", rxHz: 146520000, txHz: 146520000 }), newChannel({ name: "REPEATER", rxHz: 146940000, txHz: 146340000 }));
	numberAll(m);
	return m;
}

function phoneGrid(m, { onTap = () => {}, onSelect = () => {} } = {}) {
	return new Grid({ columns: columns("channels", m, t), rows: m.channels, t, onTap, onSelect, compact: true, card: { meta: ["mode", "rxHz", "txHz"] } });
}

test("phone list: each row is a list item with its number, name and fields; a simplex channel shows one frequency", () => {
	const m = channels();
	const g = phoneGrid(m);
	const items = all(g.el, cls("grid-item"));
	assert.equal(items.length, 2);
	assert.match(items[0].textContent, /^1SIMPLEX/);
	const fields = (item) => all(item, cls("grid-item-field")).map((f) => f.textContent);
	assert.equal(fields(items[0]).filter((f) => f.startsWith("editor.col.tx")).length, 0, "the TX frequency equal to RX is left out");
	assert.ok(fields(items[1]).some((f) => f.startsWith("editor.col.tx")), "a repeater's TX frequency is shown");
	assert.equal(all(g.el, (e) => e.tagName === "TABLE").length, 0, "no table on a phone");
});

test("phone list: a tap opens the row; a long press selects it, and then a tap selects or clears another", async () => {
	const m = channels();
	const opened = [], selections = [];
	const g = phoneGrid(m, { onTap: (r) => opened.push(r), onSelect: (s) => selections.push(s.length) });
	const item = (i) => all(g.el, cls("grid-item"))[i];
	item(0).click();
	assert.deepEqual(opened, [m.channels[0]], "a tap opens");
	item(1).dispatch("pointerdown");
	await sleep(550);
	item(1).dispatch("pointerup");
	assert.deepEqual(g.selection(), [m.channels[1]], "a long press selects");
	assert.ok(cls("selected")(item(1)));
	item(0).click();
	assert.deepEqual(g.selection(), [m.channels[0], m.channels[1]], "while selecting, a tap selects");
	assert.equal(opened.length, 1, "and opens nothing");
	item(1).click();
	assert.deepEqual(g.selection(), [m.channels[0]], "a tap on a selected row clears it");
	assert.deepEqual(g.targets(), [m.channels[0]], "the actions apply to the selection");
	g.clearSelection();
	assert.deepEqual(g.targets(), [], "nothing selected: no row is a target on a phone (no focused cell)");
	assert.deepEqual(selections, [1, 2, 1, 0]);
});

test("phone list: a press let go early or scrolled away selects nothing", async () => {
	const m = channels();
	const g = phoneGrid(m);
	const item = all(g.el, cls("grid-item"))[0];
	item.dispatch("pointerdown");
	await sleep(100);
	item.dispatch("pointercancel");
	await sleep(500);
	assert.deepEqual(g.selection(), []);
});

test("row form: a contact opens with the fields its table edits, and Save keeps only what the columns accept", () => {
	const m = empty();
	const contact = newContact({ name: "TG 91", id: 91, type: "group" });
	m.contacts.push(contact);
	numberAll(m);
	const fields = rowFields(columns("contacts", m, t), contact);
	assert.deepEqual(fields.map((f) => [f.key, f.type]), [["name", "text"], ["id", "text"], ["type", "select"], ["timeslot", "select"]]);
	let saved = null;
	formDialog("Contact", fields, contact, t, (work) => (saved = work));
	const dlg = document.body.children.at(-1);
	const id = dlg.find((e) => e.id === "f-id");
	assert.equal(String(id.value), "91", "the ID as the table shows it (a browser keeps the attribute as text)");
	const save = () => dlg.find((e) => e.tagName === "BUTTON" && e.textContent === t("editor.save_record")).click();
	id.value = "99999999";
	save();
	assert.equal(saved, null, "an ID out of range is refused, as in the table");
	id.value = "3100";
	save();
	assert.equal(saved.id, 3100);
	assert.equal(contact.id, 91, "the record changes only when the page applies the result");
});

test("zone checklist: members first in order, the rest after; a tap adds at the end or removes, the arrows reorder", () => {
	const m = channels();
	m.channels.push(newChannel({ name: "THIRD", rxHz: 446000000, txHz: 446000000 }));
	numberAll(m);
	const [a, b, c] = m.channels;
	let saved = null;
	membersDialog("Zone", [b], m.channels, 3, t, (x) => x.name, (list) => (saved = list), { compact: true });
	const dlg = document.body.children.at(-1);
	const rows = () => all(dlg, cls("check-row"));
	const names = () => rows().map((r) => r.find((e) => e.tagName === "SPAN").textContent);
	const box = (name) => rows().find((r) => r.find((e) => e.tagName === "SPAN").textContent === name).find((e) => e.tagName === "INPUT");
	const toggle = (name) => {
		const x = box(name);
		x.checked = !x.checked;
		x.dispatch("change");
	};
	assert.deepEqual(names(), ["REPEATER", "SIMPLEX", "THIRD"]);
	toggle("THIRD");
	toggle("SIMPLEX");
	assert.deepEqual(names(), ["REPEATER", "THIRD", "SIMPLEX"], "added at the end, in the order tapped");
	const up = rows()[2].find((e) => e.tagName === "BUTTON" && e.attrs["aria-label"] === t("editor.move_up"));
	up.click();
	assert.deepEqual(names(), ["REPEATER", "SIMPLEX", "THIRD"]);
	toggle("REPEATER");
	assert.deepEqual(names(), ["SIMPLEX", "THIRD", "REPEATER"], "removed: back among the rest");
	dlg.find((e) => e.tagName === "BUTTON" && e.textContent === t("editor.save_record")).click();
	assert.deepEqual(saved, [a, c]);
});

test("zone checklist: at the limit the other rows can't be added", () => {
	const m = channels();
	membersDialog("Zone", [m.channels[0]], m.channels, 1, t, (x) => x.name, () => {}, { compact: true });
	const dlg = document.body.children.at(-1);
	const boxes = all(dlg, (e) => e.tagName === "INPUT" && e.attrs.type === "checkbox");
	assert.deepEqual(boxes.map((x) => [x.checked, x.disabled]), [[true, false], [false, true]]);
});
