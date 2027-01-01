// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The privacy page's data (privacy.js): the IDs this browser remembers (a flasher use's flash log id, a problem report's
// id), the IDs a user types, and the two requests (POST privacy/erase, privacy/requests). No DOM here, so the Node
// tests can use it.

export const STORE = "rfoundry.privacy.ids";
export const KEEP = 20;		// remembered IDs, newest first
export const ERASE_MAX = 50;	// IDs per erase request
export const KINDS = ["copy", "object", "other"];

const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
export const isId = (s) => UUID.test(s);

const store = (s) => s ?? globalThis.localStorage;

// The remembered IDs, newest first: [{id, kind: "use"|"report", task, radio, date (ISO)}]. Anything unreadable is none
export function rememberedIds(storage) {
	try {
		const list = JSON.parse(store(storage)?.getItem(STORE) || "[]");
		return Array.isArray(list) ? list.filter((x) => x && isId(String(x.id))) : [];
	} catch (e) {
		return [];
	}
}

function save(list, storage) {
	try {
		store(storage)?.setItem(STORE, JSON.stringify(list.slice(0, KEEP)));
	} catch (e) { /* private mode, storage full or off: the page goes on without */ }
}

// Remember an ID the page sent (an ID that isn't a UUID, such as a practice run's, is not kept)
export function rememberId({ id, kind, task = "", radio = "" }, storage, now = new Date()) {
	if (!isId(String(id || ""))) return;
	const entry = { id: String(id).toLowerCase(), kind: kind === "report" ? "report" : "use", task: String(task || "").slice(0, 32),
		radio: String(radio || "").slice(0, 64), date: now.toISOString() };
	save([entry, ...rememberedIds(storage).filter((x) => x.id !== entry.id)], storage);
}

export function forgetIds(ids, storage) {
	const gone = new Set([...ids].map((x) => String(x).toLowerCase()));
	save(rememberedIds(storage).filter((x) => !gone.has(x.id)), storage);
}

// The IDs typed in a text box: one per line or separated by spaces, commas or semicolons. Returns {ids, bad}, each
// without repeats; ids in lower case
export function parseIds(text) {
	const words = String(text || "").split(/[\s,;]+/).filter(Boolean);
	const ids = [...new Set(words.filter(isId).map((x) => x.toLowerCase()))];
	const bad = [...new Set(words.filter((x) => !isId(x)))];
	return { ids, bad };
}

// Why a request failed, for the page to word: {why: "rate"|"refused"|"server"|"network", detail, status}
export class PrivacyError extends Error {
	constructor(why, { detail = "", status = 0 } = {}) {
		super(detail || why);
		Object.assign(this, { why, detail, status });
	}
}

async function post(api, path, body, fetchFn) {
	let r;
	try {
		r = await fetchFn(new URL(path, api), { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
	} catch (e) {
		throw new PrivacyError("network", { detail: String(e?.message || e) });
	}
	let j = null;
	try { j = await r.json(); } catch (e) { /* no JSON body */ }
	if (r.ok) return j || {};
	if (r.status === 429) throw new PrivacyError("rate", { status: r.status });
	// FastAPI's own validation errors carry a list, the service's refusals a string
	const detail = typeof j?.detail === "string" ? j.detail : Array.isArray(j?.detail) ? j.detail.map((x) => x?.msg).filter(Boolean).join("; ") : "";
	if (r.status === 422 || r.status === 400) throw new PrivacyError("refused", { detail, status: r.status });
	throw new PrivacyError("server", { detail, status: r.status });
}

// Delete the data of these IDs, and with myIp everything sent from this address: ERASE_MAX IDs a request. Returns the
// counts added up: {uses, reports, addressed}. The error of a later request has the counts until then (done) and the
// IDs already sent (erased)
export async function eraseData({ api, ids = [], myIp = false, fetchFn = globalThis.fetch }) {
	const total = { uses: 0, reports: 0, addressed: 0 };
	const batches = [];
	for (let i = 0; i < ids.length; i += ERASE_MAX) batches.push(ids.slice(i, i + ERASE_MAX));
	if (!batches.length) batches.push([]);
	for (const [i, batch] of batches.entries()) {
		const body = { ...(batch.length ? { ids: batch } : {}), ...(myIp && i === 0 ? { my_ip: true } : {}) };
		let j;
		try {
			j = await post(api, "privacy/erase", body, fetchFn);
		} catch (e) {
			throw i ? Object.assign(e, { done: total, erased: ids.slice(0, i * ERASE_MAX) }) : e;
		}
		for (const k of Object.keys(total)) total[k] += Number(j[k]) || 0;
	}
	return total;
}

// A question or a request for a copy, answered by the maintainers by hand. Returns the request's id
export async function sendRequest({ api, kind, message, replyTo = "", fetchFn = globalThis.fetch }) {
	const j = await post(api, "privacy/requests", { kind: KINDS.includes(kind) ? kind : "other", message: String(message).trim(),
		reply_to: String(replyTo || "").trim() }, fetchFn);
	return j.id ?? "";
}
