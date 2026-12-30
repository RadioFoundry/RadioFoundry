// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The codeplug to merge (merge.js): from a file, or from a web address. Every format Open File takes but CSV tables,
// which have an import of their own. The address is fetched by the browser itself: no other service sees it.

import { openFile } from "./open.js";
import { decode, empty } from "./model.js";
import { importQdmr } from "./qdmr.js";
import { importChirp, isChirp } from "./chirp.js";
import { importChirpImg } from "./chirp_img.js";
import { PartReader, joinParts } from "./partstream.js";

// code: the editor.merge.err.* text
export class SourceError extends Error {
	constructor(code, params = {}) {
		super(code);
		this.name = "SourceError";
		this.code = code;
		this.params = params;
	}
}

export const MAX_BYTES = 32 << 20;	// a dump of the largest data flash fits
const TIMEOUT_MS = 30000;	// for an answer to begin
const KNOWN = /\.(ya?ml|csv|bin|zip|img|g77)$/i;

// {model, notes: [{code, n}] (note texts of the format's own import), notePrefix, zone: the file's name for a zone}
export async function readSource(name, bytes, radios) {
	const f = await openFile(name, bytes, { radios });
	const zone = name.replace(/\.[^.]*$/, "");
	if (f.kind === "image") return { model: decode(f.image), notes: [], zone };
	if (f.kind === "converted") return { model: f.model, notes: f.notes, notePrefix: "editor.qdmr.note.", zone };
	if (f.kind === "foreign") throw new SourceError("foreign");
	if (f.kind === "csv" || f.kind === "csv-set") throw new SourceError("csv");
	const model = empty();
	if (f.kind === "yaml") return { model, notes: importQdmr(model, f.text, { partial: true }).notes, notePrefix: "editor.qdmr.note.", zone };
	const { notes } = f.kind === "chirp-img" ? importChirpImg(model, f.bytes, zone) : importChirp(model, f.text, zone);
	return { model, notes, notePrefix: "editor.chirp.note.", zone };
}

// The address of the file itself: a page that shows a file on GitHub or GitLab becomes the file it shows, which those
// sites also let other sites read
export function fileUrl(text) {
	let u;
	try {
		u = new URL(String(text).trim());
	} catch {
		throw new SourceError("bad_url");
	}
	if (u.protocol !== "https:" && u.protocol !== "http:") throw new SourceError("bad_url");
	const p = u.pathname.split("/").filter(Boolean);
	if (u.hostname === "github.com" && (p[2] === "blob" || p[2] === "raw")) return new URL(`https://raw.githubusercontent.com/${[p[0], p[1], ...p.slice(3)].join("/")}`);
	if (u.hostname === "gist.github.com" && p.length === 2) return new URL(`https://gist.githubusercontent.com/${p[0]}/${p[1]}/raw`);
	if (u.pathname.includes("/-/blob/")) u.pathname = u.pathname.replace("/-/blob/", "/-/raw/");
	return u;
}

// The name to open bytes under: the address's own when it tells the format, else one by what the bytes are
export function nameFor(url, bytes) {
	let last = url.pathname.split("/").filter(Boolean).pop() ?? "";
	try {
		last = decodeURIComponent(last);
	} catch {
		// a stray %: the name as it is
	}
	if (KNOWN.test(last)) return last;
	const base = last.replace(/\.(txt|raw)$/i, "") || url.hostname;
	if (bytes[0] === 0x50 && bytes[1] === 0x4B) return `${base}.zip`;
	if (bytes.subarray(0, 4096).includes(0)) return `${base}.bin`;
	return `${base}.${isChirp(new TextDecoder().decode(bytes)) ? "csv" : "yaml"}`;
}

// A codeplug from a web address: {name, bytes}, or {name, parts, cut} when it came in parts (partstream.js). An
// address can stream: progress({bytes, parts}) is called as it comes, stop ends the reading and keeps the parts that
// are complete, signal gives it up. cut: the connection broke, and only the complete parts are there
export async function fetchSource(text, { fetchImpl = (...a) => fetch(...a), secure = globalThis.location?.protocol === "https:",
	progress = () => {}, stop = null, signal = null } = {}) {
	const url = fileUrl(text);
	if (secure && url.protocol === "http:") throw new SourceError("not_https");
	// only the wait for an answer is limited: a stream may be quiet for as long as it likes
	const ctl = new AbortController(), timer = setTimeout(() => ctl.abort(), TIMEOUT_MS);
	const quit = () => ctl.abort();
	stop?.addEventListener("abort", quit);
	signal?.addEventListener("abort", quit);
	if (stop?.aborted || signal?.aborted) quit();
	const chunks = [];
	let size = 0, parts = null, cut = false;
	try {
		const r = await fetchImpl(url.href, { credentials: "omit", referrerPolicy: "no-referrer", signal: ctl.signal,
			headers: { Accept: "application/yaml, application/x-ndjson, text/event-stream, */*;q=0.5" } });
		clearTimeout(timer);
		if (!r.ok) throw new SourceError("http", { status: r.status });
		if (Number(r.headers.get("content-length")) > MAX_BYTES) throw new SourceError("too_big");
		const events = /^text\/event-stream/i.test(r.headers.get("content-type") ?? "");
		parts = new PartReader({ events });
		for (const reader = r.body.getReader(); ;) {
			const { done, value } = await reader.read();
			if (done) break;
			size += value.length;	// counted as it comes: the length a server gives is only what it says
			if (size > MAX_BYTES) throw new SourceError("too_big");
			chunks.push(value);
			parts.push(value);
			progress({ bytes: size, parts: parts.parts.length });
		}
		parts.end();
	} catch (e) {
		if (signal?.aborted) throw new SourceError("cancelled");
		// the browser doesn't say whether the site is down or doesn't let other sites read its files
		if (!parts?.parts.length || e instanceof SourceError) throw e instanceof SourceError ? e : new SourceError(stop?.aborted ? "no_parts" : "fetch");
		cut = !stop?.aborted;
	} finally {
		clearTimeout(timer);
		stop?.removeEventListener("abort", quit);
		signal?.removeEventListener("abort", quit);
		ctl.abort();	// whatever is still coming is not wanted
	}
	if (!size) throw new SourceError("empty");
	const bytes = new Uint8Array(size);
	let at = 0;
	for (const c of chunks) {
		bytes.set(c, at);
		at += c.length;
	}
	const name = nameFor(url, bytes);
	// a file of one document is opened as any other: its errors say more
	const several = parts.parts.length > 1 || (parts.parts.length && (parts.bad || parts.more));
	if (parts.events || several || cut || stop?.aborted) return { name, parts: parts.parts, bad: parts.bad, cut };
	if (/^\s*<(!doctype html|html)/i.test(new TextDecoder().decode(bytes.subarray(0, 512)))) throw new SourceError("web_page");
	return { name, bytes };
}

// The codeplug that parts make, as readSource gives one
export function readParts(name, { parts, bad = 0, cut = false }) {
	if (!parts.length) throw new SourceError("no_parts");
	const model = empty(), { notes } = importQdmr(model, joinParts(parts), { partial: true });
	const own = [...(cut ? [{ code: "cut", n: parts.length }] : []), ...(bad ? [{ code: "bad_parts", n: bad }] : [])];
	return { model, notes, notePrefix: "editor.qdmr.note.", own, zone: name.replace(/\.[^.]*$/, "") };
}
