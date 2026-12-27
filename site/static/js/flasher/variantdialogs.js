// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Two dialogs for radios with [hardware] variants (board.toml): the confirmation a variant may ask for before an
// install (variant confirm: title, points, ack), and "How do I identify my hardware version?" (variant_check, each
// variant's identify line, the Auto-detect button where the step has one). The text is the board's; the code is shared.

import { h, t, button } from "./dom.js";
import * as diag from "../diag.js";

// The variants whose confirmation the user accepted on this page load: asked once per variant, not again on a retry
const accepted = new Set();

// Asked when Install is pressed for a variant that names a confirm (verdict vd, variant.js). Resolves true to write:
// at once when the variant asks nothing or was accepted already, else once the user ticks the box and presses Install
export function acceptVariant(vd) {
	const c = vd?.variant?.confirm;
	const key = `${vd?.variant?.code}`;
	if (!c || accepted.has(key)) return Promise.resolve(true);
	return new Promise((done) => {
		const close = (yes) => {
			dlg.close();
			dlg.remove();
			diag.note("variant confirm", { code: vd.code, answer: yes ? "accept" : "cancel" });
			if (yes) accepted.add(key);
			done(yes);
		};
		const go = button(t("flash.vconfirm.go"), () => close(true), { danger: true, disabled: true });
		const box = h("input", { type: "checkbox", id: "vconfirm-ack", onchange: () => { go.disabled = !box.checked; } });
		const dlg = h("dialog", { class: "confirm", "aria-labelledby": "vconfirm-title", oncancel: (e) => { e.preventDefault(); close(false); } },
			h("h2", { id: "vconfirm-title" }, c.title),
			h("p", {}, t("flash.vconfirm.lead", { variant: `${vd.code} (${vd.variant.name})` })),
			h("ul", {}, c.points.map((p) => h("li", {}, p))),
			h("p", {}, h("label", { class: "check" }, box, " ", c.ack)),
			h("div", { class: "confirm-actions" }, button(t("flash.vconfirm.cancel"), () => close(false), { primary: true }), go));
		document.body.append(dlg);
		dlg.showModal();
	});
}

// The "How do I identify my hardware version?" link for a radio with variants, or null. detector: detectControl's
// parts ({go, hint, say}) when the step shows an Auto-detect button: the dialog offers it too, closing first so the
// step shows what the probe found
export function identifyLink(radio, detector = null) {
	if (!radio?.variants?.length) return null;
	const open = (e) => {
		e.preventDefault();
		const dlg = h("dialog", { class: "confirm", "aria-labelledby": "identify-title", onclose: () => dlg.remove() },
			h("h2", { id: "identify-title" }, t("flash.identify.title")),
			radio.variant_check ? h("p", {}, radio.variant_check) : null,
			h("dl", { class: "kv-list" }, radio.variants.flatMap((v) => [h("dt", {}, `${v.code}: ${v.name}`),
				h("dd", {}, v.identify || t("flash.identify.no_text"))])),
			detector ? h("p", {}, t("flash.identify.detect")) : null,
			h("div", { class: "confirm-actions" },
				detector ? button(t("flash.detect.go"), () => { dlg.close(); detector.go.click(); }) : null,
				button(t("flash.identify.close"), () => dlg.close(), { primary: true })));
		document.body.append(dlg);
		diag.note("identify help", { radio: radio.id });
		dlg.showModal();
	};
	return h("p", { class: "small" }, h("a", { href: "#", onclick: open }, t("flash.identify.link")));
}
