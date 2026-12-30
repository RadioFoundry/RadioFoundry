// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Merge in the Codeplug Editor: another codeplug, from a file or a web address, added to the open one. The first
// dialog takes the source, the second shows what would change and asks about channels that are already here; the merge
// is one undoable change.

import { register } from "./extensions.js";
import { loadRadios } from "../codeplug/registry.js";
import { FileError } from "../codeplug/open.js";
import { QdmrError } from "../codeplug/qdmr.js";
import { ChirpError } from "../codeplug/chirp.js";
import { readSource, readParts, fetchSource, SourceError } from "../codeplug/mergesource.js";
import { planMerge, applyMerge, planEmpty, findDuplicates } from "../codeplug/merge.js";
import * as diag from "../diag.js";

const SHOWN = 8;	// renamed records named one by one; the rest are counted

register({
	toolbarItems(api) {
		return [[api.t("editor.merge"), () => ask(api)]];
	},
});

function errorText(t, e, name) {
	if (e instanceof SourceError) return t(`editor.merge.err.${e.code}`, { name, ...e.params });
	if (e instanceof FileError) return t(`editor.err.${e.code}`, { name });
	if (e instanceof QdmrError) return t(`editor.qdmr.err.${e.code}`, { name, ...e.params });
	if (e instanceof ChirpError) return t(`editor.chirp.err.${e.code}`, { name, ...e.params });
	return t("editor.err.open_failed", { error: e.message });
}

// The source: a file or an address
function ask(api) {
	const { t, h, button } = api;
	const model = api.model;
	const status = h("p", { class: "small", role: "status" });
	const gone = new AbortController();	// the dialog closed: a stream still coming is dropped
	const actions = h("p", {});
	let dialog = null, busy = false;
	const run = async (get) => {
		if (busy) return;
		busy = true;
		status.replaceChildren(t("editor.merge.loading"));
		let name = "";
		try {
			const f = await get();
			name = f.name;
			const source = f.parts ? readParts(name, f) : await readSource(name, f.bytes, await loadRadios(api.root));
			// closed meanwhile, or another codeplug opened under it: nothing to go on with
			if (!dialog.open || api.model !== model) return;
			dialog.close();
			review(api, name, source);
		} catch (e) {
			diag.note("merge source not read", { error: e.code ?? e.name });
			status.replaceChildren(errorText(t, e, name));
		} finally {
			busy = false;
			actions.replaceChildren();
		}
	};
	const file = h("input", { type: "file", accept: ".bin,.zip,.yaml,.yml,.csv,.img,.g77", hidden: true, onchange: () => {
		const f = file.files?.[0];
		file.value = "";
		if (f) run(async () => ({ name: f.name, bytes: new Uint8Array(await f.arrayBuffer()) }));
	} });
	const url = h("input", { type: "text", inputmode: "url", placeholder: "https://", "aria-label": t("editor.merge.url") });
	const fetchIt = () => run(() => {
		const stop = new AbortController();
		return fetchSource(url.value, { stop: stop.signal, signal: gone.signal, progress: ({ bytes, parts }) => {
			status.replaceChildren(t("editor.merge.receiving", { kb: Math.ceil(bytes / 1024), n: parts }));
			// an endpoint may never end: what came is enough when the user says so
			if (parts && !actions.firstChild) actions.replaceChildren(button(t("editor.merge.stop"), () => stop.abort()));
		} });
	});
	url.addEventListener("keydown", (e) => {
		if (e.key === "Enter") fetchIt();
	});
	dialog = api.dialog(t("editor.merge.title"), [
		h("p", {}, t("editor.merge.lead")),
		h("p", {}, button(t("editor.merge.file"), () => file.click(), { primary: true }), file),
		h("label", {}, t("editor.merge.url"), " ", url), h("p", {}, button(t("editor.merge.fetch"), fetchIt)),
		h("p", { class: "small muted" }, t("editor.merge.own")), status, actions,
	], null, null, () => gone.abort());
}

// What the merge would do, and the choices it leaves
function review(api, name, source) {
	const { t, h } = api;
	const theirs = source.model, model = api.model;
	const duplicates = findDuplicates(model, theirs), include = new Set();
	let unused = true, plan = null;
	const summary = h("div", { "aria-live": "polite" });
	const update = () => {
		plan = planMerge(model, theirs, { zoneName: source.zone, include, unused });
		summary.replaceChildren(...describe(api, plan, source));
	};
	const check = (label, on, set) => {
		const box = h("input", { type: "checkbox", checked: on, onchange: () => {
			set(box.checked);
			update();
		} });
		return [box, h("label", {}, box, " ", label)];
	};
	const body = [summary];
	if (duplicates.size) {
		const boxes = [];
		const rows = [...duplicates].map(([c, mine]) => {
			const [box, label] = check(t("editor.merge.dup_row", { name: c.name, mine: mine.name, mhz: (c.rxHz / 1e6).toFixed(5) }), false,
				(on) => (on ? include.add(c) : include.delete(c)));
			boxes.push([box, c]);
			return h("li", {}, label);
		});
		const [, all] = check(t("editor.merge.dup_all"), false, (on) => {
			for (const [box, c] of boxes) {
				box.checked = on;
				if (on) include.add(c);
				else include.delete(c);
			}
		});
		body.push(h("h3", {}, t("editor.merge.dup_title", { n: duplicates.size })), h("p", {}, t("editor.merge.dup_lead")), h("p", {}, all),
			h("ul", { class: "ed-merge-dups" }, ...rows));
	}
	if (theirs.contacts.length || theirs.rxLists.length || theirs.dtmfContacts.length) {
		body.push(h("p", {}, check(t("editor.merge.unused"), true, (on) => (unused = on))[1]));
	}
	update();
	api.dialog(t("editor.merge.review", { name }), body, t("editor.merge.do"), (close) => {
		// the page behind the dialog can't be edited, but a radio read can end there
		if (api.model !== model) return close();
		if (planEmpty(plan)) {
			close();
			return api.say(t("editor.merge.nothing", { name }), "info");
		}
		const n = counts(plan);
		api.change(t("editor.merge.undo", { name }), () => applyMerge(model, plan));
		close();
		return api.say(t("editor.merge.done", { name, ...n }), plan.notes.length || source.notes.length || source.own?.length ? "warn" : "ok");
	});
}

const counts = ({ add }) => ({ channels: add.channels.length, zones: add.zones.length, contacts: add.contacts.length + add.dtmfContacts.length,
	lists: add.rxLists.length, systems: add.systems.length });

function describe(api, plan, source) {
	const { t, h } = api;
	const list = (rows) => h("ul", {}, ...rows.map((x) => h("li", {}, x)));
	const out = [h("p", {}, planEmpty(plan) ? t("editor.merge.no_change") : t("editor.merge.adds", counts(plan)))];
	const same = [];
	const { contacts, dtmfContacts, rxLists, systems } = plan.mapped;
	if (contacts + dtmfContacts) same.push(t("editor.merge.same_contacts", { n: contacts + dtmfContacts }));
	if (rxLists) same.push(t("editor.merge.same_lists", { n: rxLists }));
	if (systems) same.push(t("editor.merge.same_systems", { n: systems }));
	for (const [s, entries] of plan.extend) same.push(t("editor.merge.extends", { name: s.name, n: entries.length }));
	if (same.length) out.push(list(same));
	if (plan.renamed.length) {
		const rows = plan.renamed.slice(0, SHOWN).map((r) => t("editor.merge.renamed_row", { from: r.from, to: r.to }));
		if (plan.renamed.length > SHOWN) rows.push(t("editor.merge.renamed_more", { n: plan.renamed.length - SHOWN }));
		out.push(h("p", {}, t("editor.merge.renamed")), list(rows));
	}
	const notes = [...[...(source.own ?? []), ...plan.notes].map((x) => t(`editor.merge.note.${x.code}`, { n: x.n })), ...source.notes.map((x) => t(`${source.notePrefix}${x.code}`, { n: x.n }))];
	if (notes.length) out.push(h("p", {}, t("editor.merge.notes")), list(notes));
	return out;
}
