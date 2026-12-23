// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's last crash record (the debug link's view section `crash`, docs/spec/crash-log.md) as lines for a report
// the user sends. Where it crashed and in which task, never the general registers or the stack words: those are the
// radio's memory and can hold a contact, a message or a key. No DOM here, so the Node tests can use it.

export const VIEW_CRASH = 21;

const KINDS = { 1: "fault", 2: "stack overflow", 3: "out of heap", 4: "assert", 5: "hang", 6: "stall", 7: "link lost" };
const FIELDS = ["cause", "flags", "pc", "lr", "sp", "psr", "status", "count", "arch"];

// kv: the section's keys; version: the radio's VERSION answer. [] without a record. Each line fits a report's 300
// characters
export function crashLines(kv, version = {}) {
	if (kv?.["crash.valid"] !== "1") return [];
	const get = (k) => String(kv[`crash.${k}`] ?? "").replace(/[^\w ,.-]/g, "").slice(0, 60);
	const kind = KINDS[kv["crash.kind"]] || `kind ${get("kind")}`;
	// a lost link's cause packs three fields (crash-log.md 1.1.2): in hex, or the scrub takes its digits for an ID
	const cause = kv["crash.kind"] === "7" ? `0x${(Number(kv["crash.cause"]) >>> 0).toString(16).padStart(8, "0")}` : get("cause");
	const ran = Math.round((Number(kv["crash.uptime_ms"]) || 0) / 1000);
	const out = [`radio crash record: ${kind} in ${get("task").trim() || "an interrupt"} at ${get("pc")}, build 0x${get("build")}, ran ${ran}s; `
		+ `now runs ${version.board || "?"} ${version.git || "?"} codec ${version.codec || "none"}`,
	`radio crash details: ${FIELDS.filter((k) => kv[`crash.${k}`] !== undefined).map((k) => `${k}=${k === "cause" ? cause : get(k)}`).join(" ")}`];
	const tasks = [];
	for (let i = 0; i < 8; i++) {
		const [name, where] = get(`t${i}`).split(",");
		if (where) tasks.push(`${name.trim()}=0x${where}`);
	}
	if (tasks.length) out.push(`radio crash tasks: ${tasks.join(" ")}`);
	return out.map((l) => l.slice(0, 300));
}
