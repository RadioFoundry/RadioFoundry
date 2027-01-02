// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A codeplug that comes in parts (docs/spec/qdmr-yaml.md 7): text pushed in as it arrives, from any carrier, and the
// complete parts in it. A part is a YAML document (after "---", ended by the next one or "..."), a line that is a JSON
// object, or an event of an event stream (text/event-stream) whose data is either. The parts make one codeplug: ids
// hold across them, and an id sent again replaces what it named.

import { parse } from "./yaml.js";

// The keys that tell a codeplug's part from a map inside one
const PART_KEYS = ["channels", "zones", "contacts", "groupLists", "radioFoundry"];
const isObject = (x) => x && typeof x === "object" && !Array.isArray(x);

export class PartReader {
	// events: the text is an event stream. parts: the complete ones; bad: how many couldn't be read; more: a "---" came
	// after the first one, so the text is no single document
	constructor({ events = false } = {}) {
		Object.assign(this, { events, parts: [], bad: 0, more: false, rest: "", doc: [], text: new TextDecoder() });
	}

	// bytes as they came: a character or a line can be cut anywhere
	push(bytes) {
		const lines = (this.rest + this.text.decode(bytes, { stream: true })).split("\n");
		this.rest = lines.pop();
		for (const l of lines) this.line(l.replace(/\r$/, ""));
	}

	// The stream ended by itself: what is left is the last part. One cut off leaves it out
	end() {
		if (this.rest) this.line(this.rest);
		this.rest = "";
		this.close();
	}

	line(l) {
		if (this.events) {
			if (l === "") this.close();
			else if (/^data:/.test(l)) this.doc.push(l.slice(5).replace(/^ /, ""));
			return;
		}
		if (/^(---|\.\.\.)(\s|$)/.test(l)) {
			this.close();
			if (l.startsWith("---") && (this.parts.length || this.bad)) this.more = true;
			if (l.startsWith("---") && l.slice(3).trim()) this.doc.push(l.slice(3));
			return;
		}
		if (l.startsWith("{") && (!this.doc.length || this.doc[0].startsWith("{"))) {
			try {
				const o = JSON.parse(l);
				// after a line that was no whole object, a part of its own ends what that line began
				if (!this.doc.length || PART_KEYS.some((k) => k in o)) {
					this.close();
					this.parts.push(o);
					return;
				}
			} catch {
				// not a whole object on its line: YAML
			}
		}
		if (this.doc.length || l.trim()) this.doc.push(l);
	}

	close() {
		const text = this.doc.join("\n");
		this.doc = [];
		if (!text.replace(/^\s*#.*$/gm, "").trim()) return;
		try {
			const o = parse(text);
			if (isObject(o)) this.parts.push(o);
			else if (o != null) this.bad++;	// null: nothing but a directive (%YAML 1.2)
		} catch {
			this.bad++;
		}
	}
}

// The id of a list's element: its own, or that of the one map in it ({dmr: {id: ch1}})
function idOf(x) {
	if (!isObject(x)) return null;
	const v = x.id ?? Object.values(x).find(isObject)?.id;
	return v == null || v === "" ? null : String(v);
}

function joinLists(a, b) {
	const out = [...a];
	for (const x of b) {
		const id = idOf(x), at = id == null ? -1 : out.findIndex((y) => idOf(y) === id);
		if (at < 0) out.push(x);
		else out[at] = x;
	}
	return out;
}

// Parts as one document (importQdmr): lists joined by id, maps by key, anything else the last one sent. A blank never
// takes away a list or a map
export function joinParts(parts) {
	const join = (a, b) => {
		const out = { ...a };
		for (const [k, v] of Object.entries(b)) {
			if (v == null && out[k] && typeof out[k] === "object") continue;
			if (Array.isArray(out[k]) && Array.isArray(v)) out[k] = joinLists(out[k], v);
			else out[k] = isObject(out[k]) && isObject(v) ? join(out[k], v) : v;
		}
		return out;
	};
	return parts.reduce(join, {});
}
