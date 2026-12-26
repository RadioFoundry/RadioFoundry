// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The privacy page (support/privacy.html): delete the data of the IDs this browser remembers or the user enters, or
// of this internet address, and send a question or a request for a copy (privacydata.js). The IDs come from the
// flasher (a use's flash log id) and from Report a Problem (a report's id).

import { h, t, date } from "./flasher/dom.js";
import { API } from "./api.js";
import { rememberedIds, forgetIds, parseIds, eraseData, sendRequest } from "./privacydata.js";
import { contactOk } from "./problemreport.js";

const $ = (id) => document.getElementById(id);
const say = (out, text, cls = "") => out.replaceChildren(h("p", { class: `notice ${cls}`.trim() }, text));

// A failed request in words (privacydata.js PrivacyError)
function failure(e) {
	if (e?.why === "rate") return t("privacy.err.rate");
	if (e?.why === "network") return t("privacy.err.network");
	if (e?.why === "refused") return t("privacy.err.refused", { detail: e.detail || `HTTP ${e.status}` });
	return t("privacy.err.server", { status: e?.status || "?" });
}

const taskName = (task) => (task ? t(`flash.task.${task}`) : "");

function savedList() {
	const list = rememberedIds();
	const box = $("privacy-saved-list");
	if (!list.length) return box.replaceChildren(h("p", { class: "small muted" }, t("privacy.erase.none_saved")));
	box.replaceChildren(...list.map((x) => {
		const when = new Date(x.date);
		const what = [x.kind === "report" ? t("privacy.erase.report") : taskName(x.task), x.radio,
			isNaN(when) ? "" : date(when, { dateStyle: "medium", timeStyle: "short" })].filter(Boolean).join(" · ");
		return h("label", { class: "report-check" }, h("input", { type: "checkbox", value: x.id }),
			h("span", {}, what, " ", h("span", { class: "privacy-id" }, x.id)));
	}));
}

// What happened, a sentence per kind (each with its plural form): reports deleted, uses anonymized, address removed
function erased(c) {
	const parts = [];
	if (c.reports) parts.push(t("privacy.erase.done_reports", { n: c.reports }));
	if (c.uses) parts.push(t("privacy.erase.done_uses", { uses: t("privacy.count.flashes", { n: c.uses }) }));
	if (c.addressed) parts.push(t("privacy.erase.done_addressed", { records: t("privacy.count.records", { n: c.addressed }) }));
	return parts.join(" ");
}

const anything = (c) => !!c && Object.values(c).some((n) => n > 0);

$("privacy-erase")?.addEventListener("submit", async (ev) => {
	ev.preventDefault();
	const out = $("privacy-erase-result"), go = $("privacy-erase-go");
	const picked = [...$("privacy-saved-list").querySelectorAll("input")].filter((x) => x.checked).map((x) => x.value);
	const typed = parseIds($("privacy-ids").value);
	if (typed.bad.length) return say(out, t("privacy.erase.bad_ids", { ids: typed.bad.slice(0, 5).join(", ") }), "bad");
	const ids = [...new Set([...picked, ...typed.ids])];
	const myIp = $("privacy-my-ip").checked;
	if (!ids.length && !myIp) return say(out, t("privacy.erase.nothing"), "bad");
	go.disabled = true;
	out.replaceChildren(h("p", { class: "muted" }, t("privacy.erase.sending")));
	try {
		const counts = await eraseData({ api: API, ids, myIp });
		if (!anything(counts)) return say(out, t("privacy.erase.done_none"));	// the IDs stay, to be corrected
		forgetIds(ids);
		savedList();
		$("privacy-ids").value = "";
		say(out, erased(counts), "ok");
	} catch (e) {
		// a later batch failed: what the earlier ones did, and their IDs go
		if (e?.erased?.length) {
			forgetIds(e.erased);
			savedList();
			$("privacy-ids").value = typed.ids.filter((x) => !e.erased.includes(x)).join("\n");
		}
		say(out, [anything(e?.done) ? erased(e.done) : "", failure(e)].filter(Boolean).join(" "), "bad");
	} finally {
		go.disabled = false;
	}
});

$("privacy-ask")?.addEventListener("submit", async (ev) => {
	ev.preventDefault();
	const out = $("privacy-ask-result"), go = $("privacy-ask-go");
	const kind = $("privacy-kind").value, message = $("privacy-message").value.trim(), email = $("privacy-email").value.trim();
	if (!message) return say(out, t("privacy.ask.no_message"), "bad");
	if (!contactOk(email)) return say(out, t("report.email_bad"), "bad");
	if (kind === "copy" && !email) return say(out, t("privacy.ask.email_needed"), "bad");
	go.disabled = true;
	out.replaceChildren(h("p", { class: "muted" }, t("privacy.ask.sending")));
	try {
		const id = await sendRequest({ api: API, kind, message, replyTo: email });
		$("privacy-message").value = "";
		say(out, t(email ? "privacy.ask.done" : "privacy.ask.done_no_email", { id }), "ok");
	} catch (e) {
		say(out, failure(e), "bad");
	} finally {
		go.disabled = false;
	}
});

savedList();
