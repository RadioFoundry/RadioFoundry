// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
import { h, t, button } from "./dom.js";
import * as diag from "../diag.js";

// Asked when Start Over is pressed while the radio is read or written, or between the two chips of an installation:
// starting over closes the cable, and a write that stops there leaves incomplete firmware. The transfer goes on behind
// the dialog. Resolves true to start over
export function confirmStartOver() {
	return new Promise((done) => {
		const close = (yes) => {
			dlg.close();
			dlg.remove();
			diag.note("start over confirm", { yes });
			done(yes);
		};
		const dlg = h("dialog", { class: "confirm", "aria-labelledby": "startover-title", oncancel: (e) => { e.preventDefault(); close(false); } },
			h("h2", { id: "startover-title" }, t("flash.start_over_ask.title")),
			h("p", {}, t("flash.start_over_ask.text")),
			h("div", { class: "confirm-actions" },
				button(t("flash.start_over_ask.stay"), () => close(false), { primary: true }),
				button(t("flash.start_over"), () => close(true), { danger: true })));
		document.body.append(dlg);
		dlg.showModal();
	});
}
