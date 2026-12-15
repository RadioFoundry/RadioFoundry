// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor on a phone, laid out the way Android apps are (Material Design): a top app bar that names the
// open section and holds the radio actions and a menu, a drawer with every section, a list with an add button, and a
// contextual bar in place of the app bar while rows are selected. The page (app.js) gives the content and the
// actions; nothing here knows the codeplug.

import { h, svg } from "../flasher/dom.js";

// Icons drawn as strokes in the text color (24 x 24), so they follow the theme
const PATHS = {
	menu: "M4 7h16M4 12h16M4 17h16",
	read: "M12 4v11m0 0l-5-5m5 5l5-5M5 20h14",
	write: "M12 16V5m0 0L7 10m5-5l5 5M5 20h14",
	search: "M10.5 17a6.5 6.5 0 1 1 0-13 6.5 6.5 0 0 1 0 13zM15.5 15.5L20 20",
	close: "M6 6l12 12M18 6L6 18",
	back: "M19 12H5m0 0l6-6m-6 6l6 6",
	add: "M12 5v14M5 12h14",
	copy: "M9 9h10v10H9zM5 15V5h10",
	delete: "M5 7h14M10 7V4h4v3M7 7l1 13h8l1-13",
	up: "M12 19V5m0 0l-6 6m6-6l6 6",
	down: "M12 5v14m0 0l-6-6m6 6l6-6",
};

export function icon(name) {
	if (name === "more") {
		return svg("svg", { viewBox: "0 0 24 24", class: "ed-icon", "aria-hidden": "true" },
			...[6, 12, 18].map((y) => svg("circle", { cx: 12, cy: y, r: 1.8, fill: "currentColor" })));
	}
	return svg("svg", { viewBox: "0 0 24 24", class: "ed-icon", "aria-hidden": "true" },
		svg("path", { d: PATHS[name], fill: "none", stroke: "currentColor", "stroke-width": 2, "stroke-linecap": "round", "stroke-linejoin": "round" }));
}

export function iconButton(name, label, onclick, { disabled = false } = {}) {
	return h("button", { type: "button", class: "ed-icon-btn", "aria-label": label, title: label, onclick, disabled }, icon(name));
}

// The ⋮ menu: items are [label, fn, {disabled}] or an element (a part's own button), closed after a pick
function overflow(label, items) {
	const menu = h("details", { class: "ed-menu ed-overflow" },
		h("summary", { class: "ed-icon-btn", "aria-label": label, title: label }, icon("more")),
		h("div", { class: "ed-menu-list", role: "menu" }, ...items.map((it) => (Array.isArray(it)
			? h("button", { type: "button", class: "btn", role: "menuitem", disabled: !!it[2]?.disabled, onclick: it[1] }, it[0])
			: it))));
	menu.addEventListener("click", (e) => {
		if (e.target.closest(".ed-menu-list button")) menu.open = false;
	});
	return menu;
}

// The top app bar. lead: the icon button at the start (the drawer's, or the selection's close); title: text or an
// element (the search field); actions: icon buttons; menu: the ⋮ items ({label, items})
export function appBar({ lead, title, actions = [], menu = null, selecting = false }) {
	return h("header", { class: selecting ? "ed-appbar selecting" : "ed-appbar" },
		lead,
		typeof title === "string" ? h("h2", { class: "ed-appbar-title" }, title) : title,
		h("div", { class: "ed-appbar-actions" }, ...actions, menu?.items.length ? overflow(menu.label, menu.items) : null));
}

// The drawer: a header (what is open, its state), then one row per section with its count, then links. pick(key)
// opens a section; the drawer closes on a pick, on Escape and on a tap beside it
export function drawer({ label, header, sections, current, pick, links = [] }) {
	const d = h("dialog", { class: "ed-drawer", "aria-label": label });
	const close = () => d.close();
	d.append(
		h("div", { class: "ed-drawer-head" }, ...header),
		h("nav", { class: "ed-drawer-list" }, ...sections.map(({ key, label: text, count, bad }) =>
			h("button", { type: "button", class: "ed-drawer-item" + (bad ? " has-errors" : ""), "aria-current": key === current ? "page" : null,
				onclick: () => {
					close();
					pick(key);
				} }, h("span", {}, text), count != null ? h("span", { class: "ed-drawer-count" }, String(count)) : null))),
		...(links.length ? [h("div", { class: "ed-drawer-links" }, ...links)] : []));	// append() would add a null as text
	d.addEventListener("click", (e) => {
		if (e.target === d) close();	// the backdrop: the dialog's own box outside its content
	});
	d.addEventListener("close", () => d.remove());
	document.body.append(d);
	d.showModal();
	return d;
}

// The round add button over the list
export function fab(label, onclick, { disabled = false } = {}) {
	return h("button", { type: "button", class: "ed-fab", "aria-label": label, title: label, onclick, disabled }, icon("add"));
}
