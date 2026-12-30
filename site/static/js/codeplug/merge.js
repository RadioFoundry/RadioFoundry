// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Another codeplug merged into the open one (docs/dev/codeplug-editor.md, Merging). Works on two editing models
// (model.js), so every format the editor opens can be merged. planMerge() works out everything and changes nothing;
// applyMerge() carries the plan out, inside one undoable change.
//
// What makes the other codeplug its owner's stays out: the radio's name and IDs, every radio-wide setting, a
// channel's own DMR ID, a system's radio ID, authentication key and its type's own records (what the radio polls and
// sends with a call), and APRS configurations. A file may leave all of them out or fill them with anything. Generic
// over the modes: a kind's or a system type's own rules are its mode module's (modes.js), and a kind this editor
// doesn't know keeps its bytes.

import { LIMITS, validDtmf } from "./records.js";
import { nameBytes } from "./fields.js";
import { assignNumbers, followListen, numberAll, refNumber } from "./model.js";
import { kindRow, typeRow } from "./modes.js";
import { identityKey, decodeTag, modeAreaUse, MODE_LIMITS } from "./channelmodes.js";
import { sameValue } from "./modebytes.js";

// The first characters of a name that fit max bytes
function fit(name, max) {
	let out = "", n = 0;
	for (const ch of String(name ?? "")) {
		n += nameBytes(ch);
		if (n > max) break;
		out += ch;
	}
	return out.trimEnd();
}

// A name no other record of the table has: as it is, else with the first free digit after it, cut to fit. taken: a Set
// of the names in use, which gets the new one
export function uniqueName(name, taken, max = LIMITS.name) {
	let out = fit(name, max);
	for (let n = 2; taken.has(out); n++) out = `${fit(name, max - String(n).length - 1)} ${n}`.trimStart();
	taken.add(out);
	return out;
}

// Whether a record's name is this one, or what uniqueName made of it in an earlier merge
function namedAs(have, name, max = LIMITS.name) {
	if (have === fit(name, max)) return true;
	const n = / (\d+)$/.exec(have)?.[1];
	return n != null && have === `${fit(name, max - n.length - 1)} ${n}`;
}

const isRef = (x) => x != null && typeof x === "object";
// A contact a radio can call. One without an ID is a blank in the file, and would keep the codeplug from being saved
const callable = (c) => c.type === "all" || (c.id >= 1 && c.id <= 0xFFFFFF);
const contactKey = (c) => `${c.type}:${c.type === "all" ? "" : c.id}`;
const names = (rows) => new Set(rows.map((r) => r.name));

// The contact a DMR call on the channel goes to: its own, else the first in its RX group list that isn't private
const target = (c) => (isRef(c.contact) ? c.contact : c.rxList?.contacts?.find((x) => isRef(x) && x.type !== "private") ?? null);

// What makes two channels the same: frequencies, color code, talkgroup and timeslot; on FM the tones and bandwidth in
// their place, on another mode that mode's settings. sysOf: a system's stand-in, equal for systems that are the same
function channelKey(c, sysOf) {
	const tg = target(c);
	const dmr = [c.colorCode, tg?.timeslot || c.timeslot];
	const to = tg ? contactKey(tg) : "";
	// the frequencies the editor would keep: a file can give a TX to a channel that only receives
	const { rxHz, txHz } = followListen({ rxHz: c.rxHz, txHz: c.txHz });
	if (!c.kind) return JSON.stringify(c.mode === "dmr" ? ["dmr", rxHz, txHz, to, ...dmr] : ["fm", rxHz, txHz, c.rxTone, c.txTone, c.bw]);
	const mod = kindRow(c.kind)?.module;
	const params = mod ? mod.encode(c.params, null) : decodeTag(c.tagRaw)?.params ?? [];
	return JSON.stringify([c.kind, sysOf(c.system), ...(mod?.ownFreqs === false ? [] : [rxHz, txHz]),
		...(!mod || mod.contacts ? [to] : []), ...(!mod || mod.recordFields?.includes("colorCode") ? dmr : []), ...params]);
}

const plainKeys = (s) => (s.trafficKeys ?? []).map(({ slot, ...k }) => k);

// Whether system s can stand for theirs: {system, add: entries it lacks}, or null. A trunked system is the same by its
// identity, and takes the other's sites. A conventional one only holds keys, and its identity is often left at its
// default: it is the same when it has every key of theirs, or, when theirs came without keys, by its name too
function sameSystem(s, theirs) {
	if (s.type !== theirs.type) return null;
	const mod = typeRow(s.type)?.module;
	if (!mod || identityKey(s) !== identityKey(theirs)) return null;
	if (mod.conventional) {
		const keys = plainKeys(theirs), have = plainKeys(s);
		const same = keys.length ? keys.every((k) => have.some((x) => sameValue(x, k))) : s.name === theirs.name;
		return same ? { system: s, add: [] } : null;
	}
	const add = mod.mergeEntries?.(s, theirs) ?? null;
	return add && { system: s, add: add.map((e) => ({ ...e, raw: null })) };
}

// The systems of theirs: Map of each to {system, add}, system one of mine or null for a new one
function matchSystems(mine, theirs) {
	const out = new Map(), grown = new Map();
	for (const s of theirs.systems ?? []) {
		let hit = null;
		for (const x of mine.systems ?? []) {
			// two of theirs can be one of mine: the second is compared with what the first brought too
			const had = grown.get(x) ?? [];
			hit = sameSystem({ ...x, entries: [...x.entries, ...had] }, s);
			if (!hit) continue;
			hit.system = x;
			grown.set(x, [...had, ...hit.add]);
			break;
		}
		out.set(s, hit ?? { system: null, add: [] });
	}
	return out;
}

// The channels of theirs that mine already has: Map of each to mine
export function findDuplicates(mine, theirs, systems = matchSystems(mine, theirs)) {
	const ids = new Map();
	const sysOf = (s) => {
		const x = isRef(s) ? systems.get(s)?.system ?? s : null;
		if (x && !ids.has(x)) ids.set(x, ids.size + 1);
		return x ? ids.get(x) : 0;
	};
	const have = new Map();
	for (const c of mine.channels) {
		const k = channelKey(c, sysOf);
		if (!have.has(k)) have.set(k, c);
	}
	const out = new Map();
	for (const c of theirs.channels) {
		const hit = have.get(channelKey(c, sysOf));
		if (hit) out.set(c, hit);
	}
	return out;
}

// The octets the settings area lacks for mine with these systems, entries and channels: it holds the systems, their
// entries and keys, and the channels' modes. Sized on copies, with the numbers the merge would give
function areaShort(mine, add, extend) {
	if (!add.systems.length && !extend.size && !add.channels.some((c) => c.kind)) return 0;
	const systems = [...(mine.systems ?? []), ...add.systems].map((s) => ({ ...s, entries: [...s.entries, ...(extend.get(s) ?? [])] }));
	// a fallback takes the same room whatever channel it is
	const channels = [...mine.channels, ...add.channels].map((c) => ({ ...c, fallback: c.fallback ? 1 : null }));
	assignNumbers(systems, MODE_LIMITS.systems);
	assignNumbers(channels, LIMITS.channels);
	const { used, max } = modeAreaUse({ ...mine, systems, channels }, mine.base.bytes);
	return Math.max(0, used - max);
}

// The plan of a merge: {add: {table: new records}, extend: [[a system of mine, its new entries]], duplicates (Map),
// mapped: {contacts, rxLists, dtmfContacts, systems: how many of theirs are records of mine}, renamed: [{table, from,
// to}], notes: [{code, n}]}. Neither model is changed.
//   zoneName: the new zone's name when the file has no zones
//   include: the duplicate channels to add all the same (a Set). The others are left out, and zones that hold them
//     get mine
//   unused: also the contacts and RX group lists no added channel uses
export function planMerge(mine, theirs, { zoneName = "Import", include = new Set(), unused = true } = {}) {
	const notes = new Map();
	const note = (code, n = 1) => n && notes.set(code, (notes.get(code) || 0) + n);
	const add = { channels: [], zones: [], contacts: [], rxLists: [], dtmfContacts: [], systems: [] };
	const mapped = { contacts: 0, rxLists: 0, dtmfContacts: 0, systems: 0 };
	const renamed = [];
	const room = (table, max = LIMITS[table]) => (mine[table]?.length ?? 0) + add[table].length < max;
	const taken = Object.fromEntries(Object.keys(add).map((t) => [t, names(mine[t] ?? [])]));
	const named = (table, name, fallback) => {
		const from = fit(name, LIMITS.name) || fallback, to = uniqueName(from, taken[table]);
		if (to !== from) renamed.push({ table, from, to });
		return to;
	};

	// Systems
	const systems = matchSystems(mine, theirs), duplicates = findDuplicates(mine, theirs, systems);
	const wanted = theirs.channels.filter((c) => !duplicates.has(c) || include.has(c));
	const extend = new Map(), sysMap = new Map();
	let entries = (mine.systems ?? []).reduce((n, s) => n + s.entries.length, 0);
	for (const [s, { system, add: more }] of systems) {
		if (system) {
			mapped.systems++;
			sysMap.set(s, system);
			if (entries + more.length > MODE_LIMITS.entries) note("entries_full", more.length);
			else if (more.length) {
				extend.set(system, [...(extend.get(system) ?? []), ...more]);
				entries += more.length;
			}
			continue;
		}
		// a type this editor doesn't know: its records name the system by its old number, in bytes it can't rewrite
		if (!typeRow(s.type)) {
			note("system_unknown");
			continue;
		}
		if (!room("systems", MODE_LIMITS.systems) || entries + s.entries.length > MODE_LIMITS.entries) {
			note("systems_full");
			continue;
		}
		entries += s.entries.length;
		if (s.secret) note("auth_keys");
		const x = { ...s, number: null, name: named("systems", s.name, typeRow(s.type).short), ownId: 0, secret: null, fallback: null, raw: null,
			entries: s.entries.map((e) => ({ ...e, raw: null })), trafficKeys: plainKeys(s), owned: [] };
		add.systems.push(x);
		sysMap.set(s, x);
	}

	// Contacts and lists, when something uses them first, so a full table leaves out those nothing needs
	const contactMap = new Map(), listMap = new Map();
	const mineContacts = new Map();
	for (const c of mine.contacts) mineContacts.set(contactKey(c), [...(mineContacts.get(contactKey(c)) ?? []), c]);
	const takeContact = (c) => {
		if (contactMap.has(c)) return contactMap.get(c);
		if (!callable(c)) return null;
		// one of mine with a timeslot of its own would move the call to it: then theirs is added beside it
		const same = mineContacts.get(contactKey(c)) ?? [];
		let to = same.find((x) => x.timeslot === c.timeslot) ?? same.find((x) => !x.timeslot) ?? null;
		if (to) mapped.contacts++;
		else if (!room("contacts")) note("contacts_full");
		else {
			to = { ...c, number: null, name: named("contacts", c.name, `${c.type === "private" ? "ID" : "TG"} ${c.id}`) };
			add.contacts.push(to);
			mineContacts.set(contactKey(c), [...same, to]);
		}
		contactMap.set(c, to);
		return to;
	};
	const takeList = (l) => {
		if (listMap.has(l)) return listMap.get(l);
		const members = [...new Set(l.contacts.filter(isRef).map(takeContact).filter(Boolean))];
		// the order counts: the first talkgroup is where a channel without a contact calls
		const same = [...mine.rxLists, ...add.rxLists].filter((x) => x.contacts.length === members.length && x.contacts.every((c, i) => c === members[i]));
		let to = members.length ? same.find((x) => x.name === l.name) ?? same[0] ?? null : null;
		if (to) mapped.rxLists++;
		else if (members.length && !room("rxLists")) note("lists_full");
		else if (members.length) {
			to = { ...l, number: null, name: named("rxLists", l.name, "List"), contacts: members };
			add.rxLists.push(to);
		}
		listMap.set(l, to);
		return to;
	};

	// Channels
	const chanMap = new Map([...duplicates].filter(([c]) => !include.has(c)));
	const fallbacks = [];
	for (const c of wanted) {
		const mod = c.kind ? kindRow(c.kind)?.module : null;
		const system = isRef(c.system) ? sysMap.get(c.system) ?? null : null;
		// a channel that takes its frequencies from a system is nothing without it
		if (c.kind && !system && (mod ? mod.systemType && !mod.optionalSystem : c.system != null)) {
			note("no_system");
			continue;
		}
		if (!room("channels")) {
			note("channels_full");
			continue;
		}
		const x = { ...c, number: null, name: named("channels", c.name, "Channel"), contact: isRef(c.contact) ? takeContact(c.contact) : null,
			rxList: isRef(c.rxList) ? takeList(c.rxList) : null, aprs: null, dmrId: 0, recAt: null };
		// the timeslot a contact of theirs had, its own or its list's, which mine doesn't
		const was = target(c), now = target(x);
		if (was?.timeslot && now && !now.timeslot) x.timeslot = was.timeslot;
		if (c.dmrId) note("own_ids");
		if (c.aprs) note("aprs");
		if (refNumber(c.contact) && !x.contact) note("no_contact");
		if (c.kind) {
			if (c.system != null && !system) note("system_missing");
			Object.assign(x, { system, fallback: null, params: c.params && { ...c.params } });
			if (c.fallback != null) fallbacks.push([x, c.fallback]);
		}
		// a DMR channel with nobody to call calls talkgroup 9
		if (c.mode === "dmr" && !c.kind && !c.rxOnly && !target(x)) note("no_talkgroup");
		add.channels.push(x);
		chanMap.set(c, x);
	}
	for (const [s, { system }] of systems) if (!system && sysMap.has(s) && s.fallback != null) fallbacks.push([sysMap.get(s), s.fallback]);
	for (const [x, was] of fallbacks) {
		x.fallback = chanMap.get(was) ?? null;
		if (!x.fallback) note("fallback");
	}

	if (unused) {
		theirs.contacts.forEach(takeContact);
		theirs.rxLists.forEach(takeList);
		const codes = new Set(mine.dtmfContacts.map((d) => d.code));
		for (const d of theirs.dtmfContacts) {
			if (!validDtmf(d.code)) continue;
			if (codes.has(d.code)) mapped.dtmfContacts++;
			else if (!room("dtmfContacts")) note("dtmf_full");
			else {
				codes.add(d.code);
				add.dtmfContacts.push({ ...d, number: null, name: named("dtmfContacts", d.name, d.code) });
			}
		}
	}

	// Zones. One whose channels are all in a zone of mine by that name, or by the one an earlier merge gave it, is there
	// already
	const addZone = (name, channels) => {
		if (!room("zones")) return note("zones_full");
		return add.zones.push({ name: named("zones", name, "Zone"), channels, slot: null, last: 0 });
	};
	for (const z of theirs.zones) {
		const channels = [...new Set(z.channels.map((c) => chanMap.get(c)).filter(Boolean))];
		if (!channels.length) note("zone_empty");
		else if (mine.zones.some((x) => namedAs(x.name, z.name) && channels.every((c) => x.channels.includes(c)))) note("zone_same");
		else addZone(z.name, channels.slice(0, LIMITS.zoneChannels));
	}
	if (!theirs.zones.length && add.channels.length) {
		const channels = [...new Set(theirs.channels.map((c) => chanMap.get(c)).filter(Boolean))];
		for (let i = 0; i < channels.length; i += LIMITS.zoneChannels) addZone(zoneName, channels.slice(i, i + LIMITS.zoneChannels));
	}
	note("area_full", areaShort(mine, add, extend));
	return { add, extend: [...extend], duplicates, mapped, renamed, notes: [...notes].map(([code, n]) => ({ code, n })) };
}

// Whether a plan changes anything
export const planEmpty = (p) => !p.extend.length && Object.values(p.add).every((rows) => !rows.length);

// The plan carried out on mine. New records follow the last one of their table, as a block when it fits; else they
// take the free numbers
export function applyMerge(mine, plan) {
	for (const [table, rows] of Object.entries(plan.add)) {
		if (!rows.length) continue;
		if (table !== "zones") {
			const last = Math.max(0, ...(mine[table] ?? []).map((x) => x.number || 0));
			const max = table === "systems" ? MODE_LIMITS.systems : LIMITS[table];
			if (last + rows.length <= max) rows.forEach((r, i) => (r.number = last + 1 + i));
		}
		mine[table] = [...(mine[table] ?? []), ...rows];
	}
	for (const [s, entries] of plan.extend) s.entries = [...s.entries, ...entries];
	numberAll(mine);
	for (const table of Object.keys(plan.add)) if (table !== "zones" && plan.add[table].length) mine[table].sort((a, b) => (a.number ?? Infinity) - (b.number ?? Infinity));
}
