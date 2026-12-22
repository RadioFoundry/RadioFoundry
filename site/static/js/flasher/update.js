// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Updating a radio that runs RadioFoundry: which build it runs (the debug link's preset= and off=, or on older firmware
// its features= list matched against the releases), the build the update installs, and the features that came after it.
//
//   currentBuild(probe, radio, releases, reported, match, features)   what runs: {kind: "preset" | "custom" | "unknown", ...}
//   makeRoom(sel, bytes), moveToPreset(sel, id)         what goes when the update's build is too big for the radio
//   planUpdate(cur, sel, decided)                           the update's selection, what it adds and leaves out
//
// An update never moves a radio off its variant, and never changes the language it starts in unless the user picks
// one: a build from the build service is matched to its variant by its exact switch set (the service's record of it,
// match: GET /v1/builds/match), and the start language comes from VERSION start= or that record.

import { START_SINCE, packCode, startCode, startKnownAt } from "./langsuggest.js";
import { hasTime, knownAt } from "./switchsince.js";

// The commit time (#643) from which the build service says preset=<variant> for a build that is one. An older service
// build says custom whatever it is, so one with all of a variant and something more is that variant from before a
// feature left it. On a newer one the something more is the user's choice
export const PRESET_SINCE = 1794924691;

// The test switches (docs/feature-matrix.md's group of that name). An older update page turned them on by itself, so
// they don't make a build custom, and an update never turns on a new one
const TEST_GROUP = "Bench";
const testSwitches = (features) => new Set(features.filter((f) => f.group === TEST_GROUP).map((f) => f.name));

const split = (s) => String(s || "").split(",").filter(Boolean);
const sameCommit = (e, git) => !!git && !!e.git && (e.git.startsWith(git) || git.startsWith(e.git));
const commitOf = (probe) => String(probe.git || "").replace(/-dirty$/, "");

// The release entries (releases.json, this board's) of the build on the radio: its commit's, else the newest release
// made before it (a development build between two releases). [] when none is older
export function releaseOf(probe, releases) {
	const same = releases.filter((e) => sameCommit(e, commitOf(probe)));
	if (same.length) return same;
	const at = Number(probe.version?.git_time) || 0;
	const before = releases.filter((e) => at && e.git_time && e.git_time <= at);
	const newest = before.reduce((a, e) => (!a || e.git_time > a.git_time ? e : a), null);
	return newest ? before.filter((e) => e.version === newest.version) : [];
}

// What the radio runs:
//   {kind: "preset", preset, off, old}   a release variant (off: null on firmware that doesn't say)
//   {kind: "custom", off, old}           a build of its own, every switch known
//   {kind: "unknown", guess, old}        older firmware whose features= list fits no one variant, or a custom build that
//                                        doesn't say its off=; guess: the closest
// start: the start-language switches it has on (planUpdate keeps them); null: not known (the off= rule applies)
// startAsk: start switches an earlier update may have turned on by mistake (an Update asked for this build, or no record
// says whether it has them, and the firmware doesn't say start=): the user keeps the language or goes back to English, decided[START_KEEP]
// known: every switch the build knew: with match its features and off=, exactly; else by its git_time (switchsince.js),
// with every switch the radio or its release names
// unsure: without match, the switches nothing says the build knew or didn't (planUpdate names the ones it leaves out)
// packs: for a variant with other languages built in, {name: on} of each language pack the build knew (planUpdate keeps them)
// on: the switches the build is known to have on: the record's, else what features= and its release name (not all)
// old: the release entries it came from (releaseOf); each also carries the probe. reported: the names features= can
// carry (features.json reported). match: the build service's record of the radio's build, {features, from_update}
// (GET /v1/builds/match), or null
export function currentBuild(probe, radio, releases, reported, match = null, features = []) {
	const v = probe.version || {};
	const old = releaseOf(probe, releases);
	const said = { probe };
	const offNames = new Set(split(v.off));
	said.on = new Set([...split(probe.features), ...(v.preset === "custom" ? [] : split(old.find((e) => e.variant === v.preset)?.features))]
		.filter((n) => !offNames.has(n)));
	const told = v.start !== undefined ? { start: startSwitches(v.start) } : {};
	// off= too long for the reply: left out of it, the preset name isn't (debuglink.md 3.1). A custom build without it
	// is matched by features= below
	const names = features.map((f) => f.name);
	const byTime = names.length ? knownAt(names, v.git_time) : null;
	if (byTime) {
		const named = new Set([...split(v.off), ...split(probe.features), ...old.flatMap((e) => [...split(e.features), ...split(e.off)])]);
		for (const n of names) if (named.has(n)) byTime.add(n);
		if (!match && !old.some((e) => sameCommit(e, commitOf(probe)))) said.unsure = names.filter((n) => !byTime.has(n) && !hasTime(n));
	}
	if (v.preset && v.preset !== "custom" && v.off === undefined)
		return { ...said, kind: "preset", preset: v.preset, off: null, old, ...told, ...(byTime ? { known: byTime } : {}) };
	if (v.preset && v.off !== undefined) {
		const off = split(v.off);
		// a record of another build at the same commit (a preset built elsewhere): it lacks something the radio reports
		const switches = new Set([...(match?.features || []), ...Object.values(radio.config).flat()]);
		if (match && v.preset !== "custom" && [...said.on].some((n) => switches.has(n) && !match.features.includes(n))) match = null;
		if (match) said.on = new Set(match.features);
		const known = match ? new Set([...match.features, ...off]) : byTime;
		// the switches it has on: the record's, else what it knew and off= doesn't name
		const on = match ? match.features : known && [...known].filter((n) => !off.includes(n) && !radio.unsupported.includes(n));
		const start = told.start ?? (on ? on.filter((n) => startCode(n)) : null);
		// off= doesn't name a switch the radio couldn't have then either, so without a record a start language is a guess
		const startAsk = !told.start && (match ? match.from_update : true) && start?.length ? start : null;
		const extra = { ...(start ? { start } : {}), ...(startAsk ? { startAsk } : {}), ...(known ? { known } : {}) };
		if (v.preset !== "custom") return { ...said, kind: "preset", preset: v.preset, off, old, ...extra };
		// the variant whose switches the build has, as far as the build knew them (a switch newer than the build
		// doesn't count)
		const preset = on && variantByRecord(radio, on, known, features, Number(v.git_time) < PRESET_SINCE);
		if (preset) {
			// not a pack that came with a start language set by mistake: it goes or stays with the user's answer
			const byStart = new Set((startAsk || []).map((n) => `LANG_${startCode(n).toUpperCase()}`));
			const packs = Object.fromEntries([...known].filter((n) => packCode(n) && !byStart.has(n)).map((n) => [n, on.includes(n)]));
			return { ...said, kind: "preset", preset, off, old, packs, ...extra };
		}
		if (match) return { ...said, kind: "custom", off, old, ...extra };
		// against the release it came from
		const same = variantOf(radio, off, old);
		if (!same) return { ...said, kind: "custom", off, old, ...extra };
		// a start switch newer than the release but not newer than the build (langsuggest.js START_SINCE) counts too
		const fromRelease = [...new Set([...old.flatMap((e) => [...split(e.features), ...split(e.off)]),
			...Object.keys(START_SINCE).filter((n) => startKnownAt(n, v.git_time))])].filter((n) => startCode(n) && !off.includes(n));
		return { ...said, kind: "preset", preset: same, off, old, ...extra, start: told.start ?? fromRelease };
	}
	// older firmware: its features= list against each variant, by the names it can report
	const rep = new Set(reported);
	// only the switches: features= also names derived ones (DMR_DATA_CORE) that no variant lists
	const have = new Set(split(probe.features).filter((n) => rep.has(n)));
	const candidates = old.length ? old.map((e) => ({ id: e.variant, on: split(e.features) }))
		: Object.entries(radio.config).map(([id, on]) => ({ id, on }));
	const miss = (c) => {
		const want = c.on.filter((n) => rep.has(n));
		return want.filter((n) => !have.has(n)).length + [...have].filter((n) => !want.includes(n)).length;
	};
	const scored = candidates.map((c) => ({ id: c.id, miss: miss(c) })).sort((a, b) => a.miss - b.miss);
	const exact = scored.filter((c) => c.miss === 0);
	// a custom build whose off= didn't fit: features= names some of the switches only, so equal there is not equal
	if (exact.length === 1 && v.preset !== "custom") return { ...said, kind: "preset", preset: exact[0].id, off: null, old, ...told };
	return { ...said, kind: "unknown", guess: scored[0]?.id || "full", old, ...told };
}

// The start switches a VERSION start= code means: none for English
function startSwitches(code) {
	const c = String(code || "").toLowerCase();
	return c && c !== "en" ? [`LANG_DEFAULT_${c.toUpperCase()}`] : [];
}

// Whether a build's switches are a variant's, languages aside: Full in Spanish, or with French added, is still Full.
// counts(name): false for a switch to leave out of the comparison
export function sameVariant(on, variantOn, counts = () => true) {
	const count = (n) => !startCode(n) && !packCode(n) && counts(n);
	const mine = on.filter(count), want = new Set(variantOn.filter(count));
	return mine.length === want.size && mine.every((n) => want.has(n));
}

// The variant a service build is, from its switches; known: every switch it knew. Left out of the comparison: the test
// switches, the ones the radio can't have now (Selection allowed: the update leaves them out), and the ones that are
// switches no more (folded into another, or always on now: features lists today's).
// more: the build may also have switches Full has lost since (PRESET_SINCE); the variant that leaves the fewest over.
// null: none
function variantByRecord(radio, on, known, features, more) {
	const now = new Set(features.map((f) => f.name)), test = testSwitches(features);
	const cant = new Set([...(radio.unsupported || []), ...(radio.not_written || []), ...(radio.unconfirmed || [])]);
	const counts = (n) => (!now.size || now.has(n)) && !test.has(n) && !cant.has(n);
	const variants = Object.entries(radio.config || {}).map(([id, list]) => [id, list.filter((n) => known.has(n))]);
	const find = (list) => variants.find(([, want]) => sameVariant(list, want, counts))?.[0] ?? null;
	return find(on) ?? (more ? find(on.filter((n) => radio.config.full.includes(n))) : null);
}

// A custom build that is a variant after all: its off list equals the variant's (in the release it came from, else now)
function variantOf(radio, off, old) {
	const offSet = new Set(off);
	const universe = new Set([...off, ...old.flatMap((e) => [...split(e.features), ...split(e.off)])].filter((n) => !startCode(n)));
	for (const e of old) {
		const on = new Set(split(e.features));
		if ([...universe].every((n) => on.has(n) !== offSet.has(n))) return e.variant;
	}
	return null;
}

// The switches the radio's build knew, null without its release (nothing counts as new then). A release lists every
// switch it has off (manifest off, tools/release.py), so its variants name them all; one from before that names only
// its variants' features, and a switch on in no variant reads as new (asked once: the next update knows it)
function knownBefore(cur, probe) {
	if (cur.known) return cur.known;
	if (!cur.old.length) return null;
	return new Set([...(cur.off || []), ...split(probe?.features), ...cur.old.flatMap((e) => [...split(e.features), ...split(e.off)])]);
}

// The update's build on sel (select.js Selection for the radio, current release). It asks nothing about features:
//   preset: the same variant again; added: its features the old build didn't have
//           optional: features the radio has and the variant no longer includes: [{name, parts}], parts: the ones that
//           need it. The page says so, and Edit Build starts with them on
//   custom: the same switches; added: the features since that Full includes, unless one needs a feature the build has off
//   unknown: the closest variant, for the build step to show
// unsure: the switches left out that the radio's build may have had (currentBuild unsure), for the page to say so
// A custom build's kept features bring what they need now: a new switch is in added, one the build had off in needed.
// dropped: [{name, blockers}] the build had on that this release can't build on the radio, because something it now
// needs the radio can't have.
// Returns {preset, added, optional, needed, dropped, unsure, startAsk, ready}: ready once startAsk, if any, is answered
// decided[START_KEEP]: true keeps cur.startAsk's language, false starts the radio in English
export const START_KEEP = "*start";
export function planUpdate(cur, sel, decided = {}) {
	const plan = planSwitches(cur, sel);
	// the start language: as the radio has it, or as the user answered when an earlier update may have set it
	const starts = sel.features.map((f) => f.name).filter((n) => startCode(n));
	if (cur.start) {
		const keep = cur.startAsk && decided[START_KEEP] !== true ? cur.start.filter((n) => !cur.startAsk.includes(n)) : cur.start;
		for (const n of starts) if (sel.on.has(n) && !keep.includes(n)) sel.set(n, false);
		for (const n of keep) if (sel.supported(n)) sel.set(n, true);
	}
	const startAsk = cur.startAsk || [];
	const unsure = cur.kind === "unknown" ? [] : (cur.unsure || []).filter((n) => !sel.on.has(n) && sel.supported(n) && !startCode(n));
	return { ...plan, unsure, startAsk, ready: !startAsk.length || START_KEEP in decided };
}

function planSwitches(cur, sel) {
	const known = knownBefore(cur, cur.probe);
	const fresh = (names) => (known ? names.filter((n) => !known.has(n) && sel.supported(n)) : []);
	const variants = Object.keys(sel.radio.config);
	const none = { optional: [], needed: [], dropped: [] };
	if (cur.kind === "unknown") {
		sel.useVariant(variants.includes(cur.guess) ? cur.guess : "full");
		return { ...none, preset: null, added: [] };
	}
	if (cur.kind === "preset" && variants.includes(cur.preset)) {
		sel.useVariant(cur.preset);
		for (const [n, on] of Object.entries(cur.packs || {})) sel.set(n, on);
		return { ...none, preset: cur.preset, added: fresh(sel.radio.config[cur.preset]), optional: optionalFeatures(cur, sel) };
	}
	// a custom build (or a variant this release no longer has): every switch as it was, the new ones as in Full. A
	// start-language switch (langsuggest.js) doesn't follow Full: one off= doesn't name is on only if the radio's
	// build could have had it (START_SINCE), else off and the radio keeps the language it has. Not by release: without
	// releases nothing counts as new (the newest language came up on every radio updated), and a build made after a
	// language's merge but before the next release that starts in it would lose it. The service's record of the build
	// (cur.known) is exact, so it decides when there is one
	// a test switch only when the build is known to have it
	const test = testSwitches(sel.features);
	const names = sel.features.map((f) => f.name).filter((n) => !test.has(n) || known?.has(n));
	const gitTime = cur.probe?.version?.git_time;
	const had = (n) => (cur.known ? cur.known.has(n) : startKnownAt(n, gitTime));
	const news = fresh(names).filter((n) => !(startCode(n) && had(n)));
	const off = new Set([...(cur.off || []), ...names.filter((n) => startCode(n) && !had(n))]);
	const kept = names.filter((n) => sel.supported(n) && (!off.has(n) || sel.required(n)) && !news.includes(n));
	sel.useVariant("full");
	// all kept ones first, so an "any of" need finds one already on; then enable() brings each one's needs
	sel.on = new Set(kept);
	for (const n of kept) {
		sel.on.delete(n);
		sel.enable(n);
	}
	// a new feature Full includes, unless it would turn on one the build has off. More than one pass: a new one may need
	// another, listed after it
	const wanted = news.filter((n) => !startCode(n) && sel.radio.config.full.includes(n));
	for (let more = true; more;) {
		more = false;
		for (const n of wanted) {
			if (sel.on.has(n)) continue;
			const was = new Set(sel.on);
			if (sel.set(n, true).some((x) => !wanted.includes(x))) sel.on = was;
			else more = true;
		}
	}
	const added = news.filter((n) => !startCode(n) && sel.on.has(n));
	// on in the radio's build (known, not in off= that leaves out what the radio can't have), now not buildable. Only
	// with off=: a variant this release dropped, on firmware that doesn't say off=, has no list of what was on
	const dropped = known && cur.off ? names.filter((n) => known.has(n) && !off.has(n) && !news.includes(n) && sel.allowed(n) && !sel.on.has(n))
		.map((name) => ({ name, blockers: sel.blockers(name) })) : [];
	const needed = [...off].filter((n) => sel.on.has(n) && !news.includes(n) && !sel.required(n));
	return { ...none, added, needed, dropped, preset: null };
}

// What a preset build has on that its variant, selected in sel, no longer includes and the radio can still have. A
// feature that needs another of them is one of its parts. Not the languages, which the update keeps, and not the test
// switches
function optionalFeatures(cur, sel) {
	const on = cur.on || new Set(), test = testSwitches(sel.features);
	const lost = sel.features.map((f) => f.name).filter((n) => on.has(n) && !sel.on.has(n) && sel.supported(n) && !startCode(n)
		&& !packCode(n) && !test.has(n));
	return grouped(sel, lost);
}

// Features as [{name, parts}]: one that needs another of them is one of its parts
export function grouped(sel, names) {
	const above = (n) => (sel.byName[n]?.needs?.all || []).find((x) => names.includes(x));
	const root = (n, seen = [n]) => (above(n) && !seen.includes(above(n)) ? root(above(n), [...seen, above(n)]) : n);
	return names.filter((n) => root(n) === n).map((name) => ({ name, parts: names.filter((n) => n !== name && root(n) === name) }));
}

// What a preset with an added language leaves out when it no longer fits, the first ones first: services for a computer
// next to the radio, then features few radios use on the air
export const ROOM = ["SNMP", "NET_USRP", "NET_RIGCTL", "NET_KISS", "NET_APRSIS", "APRS_IGATE", "NXDN", "HOTSPOT_SPLIT"];
// What it leaves out only when the user agrees, asked when ROOM isn't enough
export const ROOM_ASK = "SATELLITE_TLE";

// A feature's flash bytes on a radio, from features.json (docs/feature-matrix.md, two radios measured): the radio's own
// column, else the largest. 0: not measured
function flashBytes(feature, model) {
	const num = (s) => Number(String(s).replace(/[^\d]/g, "")) || 0;
	const by = feature?.bytes || {};
	return by[model] !== undefined ? num(by[model]) : Math.max(0, ...Object.values(by).map(num));
}

// Make room for a build `bytes` too big for the flash: turn off as few of ROOM as the sizes say are needed. The sizes are
// estimates, so the build may still not fit; the next call then turns off more. Returns the switches turned off, []
// when nothing is left; null, with sel as it was, when it takes ROOM_ASK, which the page asks about
export function makeRoom(sel, bytes) {
	const size = (n) => flashBytes(sel.byName[n], sel.radio.model);
	const need = bytes * 1.1;
	let off = [], room = 0;
	for (const n of ROOM.filter((x) => sel.on.has(x) && !sel.required(x))) {
		if (room >= need) break;
		off.push(n);
		room += size(n);
	}
	if (room < need && sel.on.has(ROOM_ASK) && !sel.required(ROOM_ASK)) return null;
	// a large one may do without the small ones before it
	for (const n of [...off]) {
		if (off.length === 1 || room - size(n) < need) continue;
		off = off.filter((x) => x !== n);
		room -= size(n);
	}
	return [...new Set(off.flatMap((n) => sel.set(n, false)))];
}

// The language packs in sel that preset `id` doesn't include: the ones the user added
export const addedPacks = (sel, id) => [...sel.on].filter((n) => packCode(n) && !sel.radio.config[id].includes(n));

// An update too big for the radio loses the language packs its preset came with first, but the one the radio starts in,
// and keeps the ones the user added. Returns the switches turned off
export function dropPresetPacks(sel, id) {
	const starts = [...sel.on].filter((n) => startCode(n)).map((n) => `LANG_${startCode(n).toUpperCase()}`);
	const off = [...sel.on].filter((n) => packCode(n) && sel.radio.config[id].includes(n) && !starts.includes(n));
	return off.flatMap((n) => sel.set(n, false));
}

// Move a custom build that doesn't fit, selected in sel, to a preset. It keeps the language it starts in and the ones the
// user added, which take the place of the preset's own. Returns what the preset doesn't include, as grouped(); not the
// test switches
export function moveToPreset(sel, id) {
	const had = sel.features.map((f) => f.name).filter((n) => sel.on.has(n)), starts = had.filter((n) => startCode(n)), added = addedPacks(sel, id), test = testSwitches(sel.features);
	sel.useVariant(id);
	for (const n of [...starts, ...added]) sel.set(n, true);
	if (starts.length || added.length) dropPresetPacks(sel, id);
	return grouped(sel, had.filter((n) => !sel.on.has(n) && !startCode(n) && !test.has(n)));
}
