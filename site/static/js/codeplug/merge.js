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
import { assignNumbers, followListen, numberAll, refNumber, remove } from "./model.js";
import { kindRow, typeRow, kindName } from "./modes.js";
import { identityKey, decodeTag, modeAreaUse, setKind, systemTx, MODE_LIMITS } from "./channelmodes.js";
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

// --- Zones brought up to date ---

// The zones of theirs; for a file without any, the one its channels go into
const zonesOf = (theirs, zoneName) => (theirs.zones.length || !theirs.channels.length || theirs.channels.length > LIMITS.zoneChannels ? theirs.zones :
	[{ name: zoneName, channels: theirs.channels }]);

// Each zone of theirs with the one of mine it can update: Map of index to zone. By name; a name with a digit from an
// earlier merge needs a channel in common too, or "Zone 2" would pass for "Zone". The best matches of all go first, so
// a file with both doesn't give "Zone" the "Zone 2" that is the other's
function matchZones(mine, zones, duplicates) {
	const out = new Map(), used = new Set(), found = [];
	zones.forEach((z, i) => {
		for (const x of mine.zones) {
			if (!namedAs(x.name, z.name)) continue;
			const same = z.channels.filter((c) => isRef(c) && x.channels.some((y) => isRef(y) && (duplicates.get(c) === y || namedAs(y.name, c.name)))).length;
			const exact = x.name === fit(z.name, LIMITS.name);
			if (same || exact) found.push({ i, x, score: same + (exact ? 0.5 : 0) });
		}
	});
	for (const { i, x } of found.sort((a, b) => b.score - a.score)) {
		if (out.has(i) || used.has(x)) continue;
		out.set(i, x);
		used.add(x);
	}
	return out;
}

// The channels of theirs that are channels of my zone, as a Map: by name, then by a name with a digit, then as exact
// duplicates (renamed there). Added to pairs, [theirs, mine] of every zone: one of theirs has two of mine when my zones
// each have their own
function pairChannels(zone, z, systems, pairs) {
	const have = zone.channels.filter(isRef), theirs = z.channels.filter(isRef);
	const duplicates = findDuplicates({ channels: have }, { channels: theirs }, systems);
	const exact = (x, c) => x.name === fit(c.name, LIMITS.name);
	// "Net" that a merge named "Net 2" is not the file's own "Net 2": the settings tell them apart first
	const digit = (x, c) => duplicates.get(c) === x && namedAs(x.name, c.name) &&
		(!have.some((y) => exact(y, c)) || !theirs.some((o) => o !== c && exact(x, o)));
	const out = new Map(pairs.filter(([c, x]) => theirs.includes(c) && have.includes(x))), used = new Set(pairs.map(([, x]) => x));
	for (const same of [digit, exact, (x, c) => namedAs(x.name, c.name), (x, c) => duplicates.get(c) === x]) {
		for (const c of theirs) {
			const x = out.has(c) ? null : have.find((y) => !used.has(y) && same(y, c));
			if (!x) continue;
			out.set(c, x);
			pairs.push([c, x]);
			used.add(x);
		}
	}
	return out;
}

// Whether a channel transmits encrypted or scrambled, and the params that hold its choice of key
const encrypts = (c) => !!kindRow(c.kind)?.module.encryptsTx?.(c, c.params);
const keyParams = (c) => Object.entries(c.params).filter(([k]) => !kindRow(c.kind).module.encryptsTx(c, { ...c.params, [k]: null }));
// Whether a channel may transmit: it is allowed to, and so is its system
const transmits = (c) => (c.kind ? !!c.tagTx && !(isRef(c.system) && !systemTx(c.system)) : !c.rxOnly);
const sameContacts = (a, b) => a.contacts.length === b.contacts.length && a.contacts.every((c, i) => c === b.contacts[i]);

// A copy of my channel x with what theirs says of the repeater: frequencies, tones, color code, timeslot, talkgroup and
// mode. The rest is my choice and stays, and so does what is safer: receive only, and encryption. Null when the mode
// can't be taken over; then the note says why
function updated(mine, x, c, { takeContact, takeList, sysMap, note }) {
	const u = { ...x, params: x.params && { ...x.params } };
	const mod = kindRow(c.kind)?.module, system = isRef(c.system) ? sysMap.get(c.system) ?? null : null;
	// without its system a channel would have no frequencies, or a key's number with none or another key behind it
	if (c.kind && (!mod || (!system && (c.system != null || (mod.systemType && !mod.optionalSystem))))) return note("update_mode"), null;
	const isDmr = (y) => (y.kind ? !!kindRow(y.kind)?.module.recordFields?.includes("colorCode") : y.mode === "dmr");
	if (encrypts(x)) {
		// clear in the file, or with another key: mine stays encrypted as it is, and a mode that can't be is refused
		if (c.kind === x.kind) {
			Object.assign(u.params, c.params, Object.fromEntries(keyParams(x)));
			u.tagTx = u.tagTx && c.tagTx;
		} else if (!(isDmr(x) && isDmr(c))) return note("update_encrypted"), null;
	} else if (c.kind) {
		setKind(mine, u, c.kind);
		Object.assign(u, { system: system ?? (u.system && mod.optionalSystem ? u.system : null), params: { ...c.params }, tagTx: u.tagTx && c.tagTx });
		if (c.kind !== x.kind) for (const k of Object.keys(mod.flags ?? {})) u[k] = !!c[k];
	} else if (x.kind || x.mode !== c.mode) {
		setKind(mine, u, 0, c.mode);
		// it gets frequencies of its own below: receive only just when mine was
		if (x.kind) u.rxOnly = !x.tagTx;
	}
	if (!c.kind && c.rxOnly && !u.kind) u.rxOnly = true;
	if (!c.kind && c.rxOnly && u.kind) u.tagTx = false;
	// mine may only listen because of the system it leaves
	if (!transmits(x) && transmits(u)) Object.assign(u, u.kind ? { tagTx: false } : { rxOnly: true });

	const now = kindRow(u.kind)?.module, has = (f) => (u.kind ? !!now.recordFields?.includes(f) : u.mode === "dmr");
	if (now?.ownFreqs !== false) Object.assign(u, { rxHz: c.rxHz, txHz: c.txHz });
	if (!u.kind && u.mode === "fm") Object.assign(u, { rxTone: c.rxTone, txTone: c.txTone, bw: c.bw });
	if (has("colorCode")) u.colorCode = c.colorCode;
	if (has("contact")) {
		// a contact of mine that makes the same call as theirs stays: same ID, and no timeslot of its own that moves it
		const slot = has("timeslot") ? target(c)?.timeslot || c.timeslot : 0;
		const calls = (a, b) => isRef(a) && contactKey(a) === contactKey(b) && (!slot || !a.timeslot || a.timeslot === slot);
		const listed = has("rxList") && isRef(c.rxList) ? [...new Set(c.rxList.contacts.filter((k) => isRef(k) && callable(k)))] : [];
		const have = isRef(x.rxList) ? x.rxList.contacts : [];
		const kept = have.length === listed.length &&
			listed.every((k, i) => calls(have[i], k) || (isRef(have[i]) && contactKey(have[i]) === contactKey(k) && have[i].timeslot === k.timeslot));
		const list = !listed.length ? null : kept ? x.rxList : takeList(c.rxList);
		if (list && list !== x.rxList && !(isRef(x.rxList) && sameContacts(list, x.rxList))) u.rxList = list;
		// no talkgroup in the file says nothing about mine
		const to = target(c);
		if (to && !calls(target(u), to)) {
			if (isRef(c.contact)) u.contact = takeContact(c.contact) ?? u.contact;
			else if (!refNumber(c.contact) && list && target({ rxList: list })) u.contact = null;
		}
	}
	if (has("timeslot")) {
		const slot = target(c)?.timeslot || c.timeslot;
		if ((target(u)?.timeslot || u.timeslot) !== slot) u.timeslot = slot;
		// the file names no talkgroup, and mine has a timeslot of its own: the same ID on the file's
		const to = target(u);
		if (!target(c) && to?.timeslot && to.timeslot !== slot) u.contact = takeContact({ ...to, timeslot: slot }) ?? u.contact;
	}
	// my ID and authentication key belong to the system it leaves
	const mineOn = (s) => isRef(s) && !!(s.ownId || s.secret);
	if (u.kind && u.system !== x.system && mineOn(x.system) && !mineOn(u.system)) note("update_system");
	return followListen(u);
}

const modeText = (c) => (c.kind ? kindName(c.kind) : c.mode === "dmr" ? "DMR" : "FM");

// What differs between my channel and its updated copy, in the fields that count in the new mode: [{field, from, to}].
// A field of the mode's own has its key as param
function changesOf(x, u) {
	const mod = kindRow(u.kind)?.module, has = (f) => (u.kind ? !!mod?.recordFields?.includes(f) : u.mode === "dmr");
	const slot = (c) => target(c)?.timeslot || c.timeslot, listens = (c) => !transmits(c);
	const rows = [["mode", modeText], ...(mod?.ownFreqs === false ? [] : [["rxHz", (c) => c.rxHz], ["txHz", (c) => c.txHz]]),
		...(!u.kind && u.mode === "fm" ? [["rxTone", (c) => c.rxTone], ["txTone", (c) => c.txTone], ["bw", (c) => c.bw]] : []),
		...(has("colorCode") ? [["colorCode", (c) => c.colorCode]] : []), ...(has("timeslot") ? [["timeslot", slot]] : []),
		...(has("contact") ? [["contact", (c) => c.contact ?? null]] : []), ...(has("rxList") ? [["rxList", (c) => c.rxList ?? null]] : []),
		...(u.kind ? [["system", (c) => c.system ?? null]] : []), ["rxOnly", listens]];
	const out = rows.map(([field, get]) => ({ field, from: get(x), to: get(u) })).filter((r) => r.from !== r.to);
	if (u.kind && u.kind === x.kind && !sameValue(mod.encode(x.params, null), mod.encode(u.params, null))) {
		for (const key of [...mod.fields().map((f) => f.key), ...(mod.optionalParams ?? [])]) if (x.params[key] !== u.params[key]) out.push({ field: "param", param: key, from: x.params[key], to: u.params[key] });
	}
	return out;
}

// The octets the settings area lacks for mine with these systems, entries and channels: it holds the systems, their
// entries and keys, and the channels' modes. Sized on copies, with the numbers the merge would give. now: my channels as
// updated, without those it deletes
function areaShort(mine, now, add, extend) {
	const had = new Set(mine.channels);
	if (!add.systems.length && !extend.size && !add.channels.some((c) => c.kind) && !now.some((c) => c.kind && !had.has(c))) return 0;
	const systems = [...(mine.systems ?? []), ...add.systems].map((s) => ({ ...s, entries: [...s.entries, ...(extend.get(s) ?? [])] }));
	// a fallback takes the same room whatever channel it is
	const channels = [...now, ...add.channels].map((c) => ({ ...c, fallback: c.fallback ? 1 : null }));
	assignNumbers(systems, MODE_LIMITS.systems);
	assignNumbers(channels, LIMITS.channels);
	const { used, max } = modeAreaUse({ ...mine, systems, channels }, mine.base.bytes);
	return Math.max(0, used - max);
}

// The plan of a merge: {add: {table: new records}, extend: [[a system of mine, its new entries]], duplicates (Map),
// mapped: {contacts, rxLists, dtmfContacts, systems: how many of theirs are records of mine}, renamed: [{table, from,
// to}], notes: [{code, n}], updates: [{index, name, zone, channels, added, gone, removed}], changed: Map of my channels to
// their updated copies, deleted: Set of my channels that go for good}. Neither model is changed.
//   zoneName: the new zone's name when the file has no zones
//   include: the duplicate channels to add all the same (a Set). The others are left out, and zones that hold them
//     get mine
//   unused: also the contacts and RX group lists no added channel uses
//   update: which zones of theirs (their indexes, a Set) bring mine of that name up to date instead of coming as new
//     ones. In updates, channels: [{channel, changes}], added: what the zone gets, gone: mine that the file's zone
//     doesn't have
//   drop: the gone channels to remove, of each updated zone by itself: a Map of its index to a Set of mine
export function planMerge(mine, theirs, { zoneName = "Import", include = new Set(), unused = true, update = new Set(), drop = new Map() } = {}) {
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
	const systems = matchSystems(mine, theirs), before = findDuplicates(mine, theirs, systems);
	const zones = zonesOf(theirs, zoneName), pairs = [];
	const updates = [...matchZones(mine, zones, before)].filter(([i]) => update.has(i)).map(([index, zone]) => ({ index, name: zones[index].name, zone }));
	const own = new Map(updates.map(({ index, zone }) => [index, pairChannels(zone, zones[index], systems, pairs)]));
	const paired = new Map([...pairs].reverse());	// the first of mine, where one of theirs has more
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

	// Channels of mine that change, then the duplicates among the rest: of what mine will be, so a new channel with an
	// updated one's old values isn't taken for it
	const fallbacks = [], changed = new Map(), changes = new Map();
	for (const [c, x] of pairs) {
		const u = updated(mine, x, c, { takeContact, takeList, sysMap, note });
		const diff = u ? changesOf(x, u) : [];
		if (!diff.length) continue;
		changed.set(x, u);
		changes.set(x, diff);
		if (u.kind && u.kind !== x.kind && c.fallback != null) fallbacks.push([u, c.fallback]);
	}
	const now = mine.channels.map((x) => changed.get(x) ?? x), mineOf = new Map([...changed].map(([x, u]) => [u, x]));
	const duplicates = new Map([...findDuplicates({ channels: now }, { channels: theirs.channels.filter((c) => !paired.has(c)) }, systems)]
		.map(([c, x]) => [c, mineOf.get(x) ?? x]));
	const wanted = theirs.channels.filter((c) => !paired.has(c) && (!duplicates.has(c) || include.has(c)));
	const chanMap = new Map([...paired, ...[...duplicates].filter(([c]) => !include.has(c))]);
	// a dropped channel goes for good only when nothing else holds it: another zone, or a channel of theirs it stands for.
	// Its place is free for a new one
	const held = new Set([...chanMap.values(), ...pairs.map(([, x]) => x)]);
	const leaves = (z, x) => updates.some((u) => u.zone === z && drop.get(u.index)?.has(x));
	const deleted = new Set(mine.channels.filter((x) => !held.has(x) && updates.some((u) => u.zone.channels.includes(x) && leaves(u.zone, x)) &&
		mine.zones.every((z) => !z.channels.includes(x) || leaves(z, x))));
	for (const c of wanted) {
		const mod = c.kind ? kindRow(c.kind)?.module : null;
		const system = isRef(c.system) ? sysMap.get(c.system) ?? null : null;
		// a channel that takes its frequencies from a system is nothing without it
		if (c.kind && !system && (mod ? mod.systemType && !mod.optionalSystem : c.system != null)) {
			note("no_system");
			continue;
		}
		if (!room("channels", LIMITS.channels + deleted.size)) {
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
	for (const up of updates) {
		const { index, zone } = up, theirsHere = [...new Set(zones[index].channels.map((c) => own.get(index).get(c) ?? chanMap.get(c)).filter(Boolean))];
		up.channels = zone.channels.filter((x) => changes.has(x)).map((x) => ({ channel: x, changes: changes.get(x) }));
		up.gone = zone.channels.filter((x) => isRef(x) && !theirsHere.includes(x));
		up.removed = up.gone.filter((x) => drop.get(index)?.has(x));
		const fresh = theirsHere.filter((x) => !zone.channels.includes(x));
		const space = Math.max(0, LIMITS.zoneChannels - zone.channels.length + up.removed.length);
		up.added = fresh.slice(0, space);
		note("zone_full", fresh.length - up.added.length);
	}
	for (const [i, z] of theirs.zones.entries()) {
		if (updates.some((x) => x.index === i)) continue;
		const channels = [...new Set(z.channels.map((c) => chanMap.get(c)).filter(Boolean))];
		if (!channels.length) note("zone_empty");
		else if (mine.zones.some((x) => namedAs(x.name, z.name) && channels.every((c) => x.channels.includes(c)))) note("zone_same");
		else addZone(z.name, channels.slice(0, LIMITS.zoneChannels));
	}
	// a file with zones says where its channels go: one it has in none of them would be added without a word
	if (theirs.zones.length) {
		const zoned = new Set(theirs.zones.flatMap((z) => z.channels));
		note("no_zone", wanted.filter((c) => chanMap.has(c) && !zoned.has(c)).length);
	}
	if (!theirs.zones.length && !updates.length && add.channels.length) {
		const channels = [...new Set(theirs.channels.map((c) => chanMap.get(c)).filter(Boolean))];
		for (let i = 0; i < channels.length; i += LIMITS.zoneChannels) addZone(zoneName, channels.slice(i, i + LIMITS.zoneChannels));
	}
	note("area_full", areaShort(mine, now.filter((_, i) => !deleted.has(mine.channels[i])), add, extend));
	return { add, extend: [...extend], duplicates, mapped, renamed, updates, changed, deleted, notes: [...notes].map(([code, n]) => ({ code, n })) };
}

// The zones of theirs that could update one of mine and would change something, as planMerge's updates
export function findUpdates(mine, theirs, { zoneName } = {}) {
	const all = new Set(zonesOf(theirs, zoneName).keys());
	return planMerge(mine, theirs, { zoneName, update: all, unused: false }).updates.filter((u) => u.channels.length || u.added.length || u.gone.length);
}

// Whether a plan changes anything
export const planEmpty = (p) => !p.extend.length && !p.changed.size && p.updates.every((u) => !u.added.length && !u.removed.length) && Object.values(p.add).every((rows) => !rows.length);

// The plan carried out on mine. New records follow the last one of their table, as a block when it fits; else they
// take the free numbers
export function applyMerge(mine, plan) {
	for (const [x, u] of plan.changed) Object.assign(x, u);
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
	for (const { zone, added, removed } of plan.updates) zone.channels = [...zone.channels.filter((c) => !removed.includes(c)), ...added];
	if (plan.deleted.size) remove(mine, "channels", plan.deleted);
	numberAll(mine);
	for (const table of Object.keys(plan.add)) if (table !== "zones" && plan.add[table].length) mine[table].sort((a, b) => (a.number ?? Infinity) - (b.number ?? Infinity));
}
