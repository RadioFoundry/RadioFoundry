// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The P25 mode modules of the Codeplug Editor (docs/spec/p25-codeplug.md): kind 2 (conventional), kind 3 (trunked)
// and system type 3 on the channel-mode layer (channelmodes.js). Bytes to fields and back, and the fields the pages
// show, as data. Talk targets are the contact list's: a group contact is a talk group, a private one a unit.

import { u8, u16, u24, u32, s8, put16, put24, put32, grow } from "./modebytes.js";

export const NAC_DEFAULT = 0x293, NAC_ANY = 0xF7E, NAC_REPEAT_ANY = 0xF7F, NAC_SET = 0x8000;
export const UNIT_MAX = 0xFFFFFE;
// Above this the editor warns: unit IDs this long are unusual (the standard's range is not checked here)
export const UNIT_WARN = 9999999;
export const WACN_ANY = 0xFFFFFF, SYSID_ANY = 0xFFFF, P25_UNKNOWN = 0xFF;
// Network IDs the radio never transmits on: WACN BEE00..BEEFF, system ID 00A. The firmware enforces it and these
// copies only let the editor show it; core/p25/p25.h (P25_WACN_NO_TX, P25_WACN_NO_TX_MASK, P25_SYSID_NO_TX) is the
// source, and a test compares the two.
export const WACN_NO_TX = 0xBEE00, WACN_NO_TX_MASK = 0xFFF00, SYSID_NO_TX = 0x00A;

const hex = (v, digits) => v.toString(16).toUpperCase().padStart(digits, "0");

// The editor's notice for a system the radio never transmits on, { key, params }, or null when it may: it names the ID
// that matched as it is in the fields, the WACN when that is in the blocked range, else the system ID
function noTxNote(f) {
	if (f.wacn != null && (f.wacn & WACN_NO_TX_MASK) === WACN_NO_TX) return { key: "editor.p25.no_tx_wacn", params: { id: hex(f.wacn, 5) } };
	if (f.sysid === SYSID_NO_TX) return { key: "editor.p25.no_tx_sysid", params: { id: hex(f.sysid, 3) } };
	return null;
}

// A NAC field: its value when set, else dflt; a value the field can't hold reads as dflt too
const nacField = (f, dflt) => ((f & NAC_SET) && !(f & 0x7000) ? f & 0x0FFF : dflt);
const nacOut = (v, dflt) => (v === dflt ? 0 : NAC_SET | (v & 0x0FFF));

// A talk group is 16 bits: a group contact above that calls talk group 1 (2)
function tgRange(c, problem) {
	const tg = c.contact && typeof c.contact === "object" ? c.contact : null;
	if (tg && tg.type === "group" && tg.id > 0xFFFF) problem.warn("contact", "p25_tg_range");
}

// --- Conventional channel (2) ---

export function decodeConv(b) {
	const sq = u8(b, 0) & 3;
	let rx = nacField(u16(b, 1), NAC_DEFAULT);
	if (rx === NAC_REPEAT_ANY) rx = NAC_DEFAULT;
	const txDflt = rx === NAC_ANY ? NAC_DEFAULT : rx;
	let tx = nacField(u16(b, 3), txDflt);
	if (tx === NAC_ANY || tx === NAC_REPEAT_ANY) tx = txDflt;
	return { squelch: sq === 1 ? 1 : 0, rxNac: rx, txNac: tx };
}

export function encodeConv(p, prev = null) {
	const v = grow(prev, 5);
	v[0] = (v[0] & ~3) | (p.squelch === 1 ? 1 : 0);
	put16(v, 1, nacOut(p.rxNac, NAC_DEFAULT));
	put16(v, 3, nacOut(p.txNac, p.rxNac === NAC_ANY ? NAC_DEFAULT : p.rxNac));
	return v;
}

// The radio-wide record (1): {unitId: 0 = the radio's DMR ID}
export function decodeUnit(b) {
	const id = b && b.length >= 4 ? u32(b, 0) : 0;
	return { unitId: id >= 1 && id <= UNIT_MAX ? id : 0 };
}

const nacText = (v) => v.toString(16).toUpperCase().padStart(3, "0");
const nacFieldDef = (key, label) => ({ key, label, type: "hex", min: 0, max: 0xFFF, digits: 3, format: nacText });

export const p25Kind = {
	id: 2,
	feature: "P25",
	systemType: null,
	contacts: true,
	ownFreqs: true,
	defaultTx: true,
	recordFields: ["contact", "rxList", "dmrId", "dmo"],
	flags: {},
	newParams: () => ({ squelch: 0, rxNac: NAC_DEFAULT, txNac: NAC_DEFAULT }),
	decode: decodeConv,
	encode: encodeConv,
	fields: () => [
		{ key: "squelch", label: "editor.p25.squelch", type: "select", options: () => [[0, "editor.p25.squelch0"], [1, "editor.p25.squelch1"]] },
		// blank: the default NAC; the TX NAC's, the RX NAC
		{ ...nacFieldDef("rxNac", "editor.p25.rx_nac"), blank: NAC_DEFAULT, help: "editor.p25.nac_any" },
		{ ...nacFieldDef("txNac", "editor.p25.tx_nac"), blank: (p) => (p.rxNac === NAC_ANY ? NAC_DEFAULT : p.rxNac) },
	],
	validate(c, p, problem) {
		tgRange(c, problem);
		if (p.rxNac === NAC_REPEAT_ANY) problem.err("rxNac", "p25_nac_repeat");
		if (p.txNac === NAC_ANY || p.txNac === NAC_REPEAT_ANY) problem.err("txNac", "p25_nac_any_tx");
	},
	settings: {
		key: "p25",
		decode: decodeUnit,
		encode: (s, prev) => {
			if (!s.unitId) return null;
			const v = grow(prev, 4);
			put32(v, 0, s.unitId);
			return v;
		},
		fields: [{ key: "unitId", label: "editor.p25.unit_id", type: "int", min: 0, max: UNIT_MAX, blank: 0, help: "editor.p25.unit_id_help" }],
		unitFallback: (dmrId) => dmrId,	// the radio's own DMR ID with no unit ID set (p25_unit_id_decode)
		validate(s, problem) {
			if (s.unitId > UNIT_WARN) problem.warn("unitId", "p25_unit_long", { max: UNIT_WARN });
		},
	},
};

// --- Trunked system (3) ---

export function decodeTsys(b) {
	const w = b && b.length >= 3 ? u24(b, 0) : 0;
	const s = u16(b, 3), ccNac = nacField(u16(b, 5), null);
	return {
		wacn: w === WACN_ANY ? null : w & 0xFFFFF,
		sysid: s === SYSID_ANY ? null : s & 0x0FFF,
		...(ccNac == null ? {} : { ccNac }),	// only until all entries have been read
		skipEnc: (u8(b, 7) & 1) !== 0,
		planOnly: (u8(b, 7) & 2) !== 0,
		noReg: (u8(b, 7) & 4) !== 0,
		holdS: u8(b, 8),
		roamDbm: s8(b, 9),
	};
}

export function encodeTsys(s, prev = null) {
	const v = grow(prev, 10);
	put24(v, 0, s.wacn == null ? WACN_ANY : s.wacn & 0xFFFFF);
	put16(v, 3, s.sysid == null ? SYSID_ANY : s.sysid & 0x0FFF);
	put16(v, 5, 0);	// former system NAC, now reserved
	v[7] = (v[7] & ~7) | (s.skipEnc ? 1 : 0) | (s.planOnly ? 2 : 0) | (s.noReg ? 4 : 0);
	v[8] = s.holdS & 0xFF;
	v[9] = s.roamDbm & 0xFF;
	return v;
}

const optHex = (key, label, max, digits) => ({ key, label, type: "hex", min: 0, max, digits, any: true, format: (v) => hex(v, digits) });
const byteOrUnknown = (key, label) => ({ key, label, type: "int", min: 0, max: 254, any: true });

// The site owns the NAC. Blank and F7E both allow a wildcard search. Zero is a fixed value.
const validNac = (n) => Number.isInteger(n) && n >= 0 && n <= 0xFFF && n !== NAC_REPEAT_ANY;
const entryNac = { ...nacFieldDef("nac", "editor.p25.nac"), blank: () => null, valid: validNac, error: "editor.problem.p25_entry_nac" };
const SITE_GROUP_MAX = 254;
const siteRow = (group, nac = null) => ({ cls: 1, group, flags: 0, control: false, rfss: null, site: null, nac, raw: null });

// Retire only a known two-byte field. A longer record retains the bytes after it at their original offset.
function clearNac(body, at) {
	if (nacField(u16(body, at), null) == null) return body;
	if (body.length === at + 2) return body.slice(0, at);
	put16(body, at, 0);
	return body;
}

// Import the old system default and per-channel NACs once, on binary or YAML input. Calculate the old
// effective NAC of every control channel before discarding its override. A disagreement needs a user choice.
function migrateNacs(s) {
	const legacy = s.fields.ccNac;
	delete s.fields.ccNac;
	const sites = s.entries.filter((e) => e.cls === 1);
	const controls = s.entries.filter((e) => e.cls === 0 && (e.control || e.nac != null));
	const groups = new Set([...sites, ...controls].map((e) => e.group));
	if (!groups.size && legacy != null) groups.add(0);
	// An unassigned group needs an unused local site number before it can own a NAC.
	if (groups.has(0xFF)) {
		let free = 0;
		while (free < 0xFF && groups.has(free)) free++;
		for (const e of [...sites, ...controls]) if (e.group === 0xFF) e.group = free;
		groups.delete(0xFF);
		groups.add(free);
	}
	for (const group of groups) {
		const members = controls.filter((c) => c.group === group);
		let site = sites.find((e) => e.group === group);
		// A standalone control channel with no filter needs no extra record in a full codeplug.
		if (!site && legacy == null && !members.some((e) => e.nac != null)) continue;
		if (!site) {
			site = siteRow(group);
			s.entries.push(site);
		}
		const explicit = site.nac != null || legacy != null || members.some((e) => e.nac != null);
		const values = new Set();
		if (site.nac != null) values.add(site.nac);
		for (const c of members) {
			values.add(c.nac ?? site.nac ?? legacy ?? NAC_ANY);
			delete c.nac;
		}
		if (!values.size && legacy != null) values.add(legacy);
		const [nac] = values;
		if (values.size > 1 || (values.size && !validNac(nac))) {
			site.nacConflict = [...values].map(nacText).join(", ");
			site.nac = null;
		} else if (explicit) site.nac = nac;
	}
}

function nacIssue(s) {
	for (const e of s.entries) {
		if ((e.cls === 1 || (e.cls === 0 && e.control)) && (!Number.isInteger(e.group) || e.group < 0 || e.group > SITE_GROUP_MAX))
			return { code: "p25_site_range", params: { max: SITE_GROUP_MAX } };
		if (e.cls !== 1) continue;
		if (e.nacConflict && e.nac == null) return { code: "p25_nac_conflict", params: { site: e.group, values: e.nacConflict } };
		if (e.nacOpaque && e.nac != null) return { code: "p25_nac_opaque", params: { site: e.group } };
		if (e.nac != null && !validNac(e.nac)) return { code: "p25_entry_nac" };
	}
}

// The recommended ham system (docs/spec/ham-trunking.md 3): WACN 0x32350 (HAM in the Radix-50 code, shifted as WACN
// names are), any system ID, site NAC 0x293, encrypted calls skipped
export const HAM_P25 = { wacn: 0x32350, nac: 0x293 };

export const p25System = {
	id: 3,
	feature: "P25_TRUNK",
	idLen: 5,
	defaultTx: false,	// a new system is listen only until the user turns transmit on
	ham: {
		name: "Ham P25",
		tx: true,
		fields: () => ({ wacn: HAM_P25.wacn, sysid: null, skipEnc: true, planOnly: false, noReg: false, holdS: 0, roamDbm: 0 }),
		asks: [],
		entries: (a) => [{ cls: 0, group: 0, flags: 0, control: true, iden: 0, chanNo: 0, rxHz: a.rxHz, txHz: a.txHz, raw: null }, siteRow(0, HAM_P25.nac)],
	},
	newFields: () => ({ wacn: null, sysid: null, skipEnc: false, planOnly: false, noReg: false, holdS: 0, roamDbm: 0 }),
	newEntries: () => [siteRow(0)],
	legacyHex: "ccNac",
	migrate: migrateNacs,
	migrationIssue: nacIssue,
	decode: decodeTsys,
	encode: encodeTsys,
	identity: (s) => `WACN ${s.wacn == null ? "*" : s.wacn.toString(16).toUpperCase()} · SYS ${s.sysid == null ? "*" : s.sysid.toString(16).toUpperCase()}`,
	sections: [
		{ id: "identity", intro: "editor.p25.intro.identity" },
		{ id: "radio" },
		{ id: "calls" },
		{ id: "fallback" },
		{ id: "roaming", advanced: true },
		{ id: "sharing" },
	],
	// the fallback channel is stored, not used yet (p25-trunking.md)
	fallbackHelp: "editor.p25.fallback_help",
	// whether the radio refuses to transmit on a system with these fields, whatever its transmit setting says
	noTx: (f) => noTxNote(f) != null,
	// the notice the system form shows for such a system: { key, params }, or null
	noTxNote,
	// a third transmit choice in the system form: transmit without registering (the field set while the radio transmits)
	noRegField: "noReg",
	fields: () => [
		{ ...optHex("wacn", "editor.p25.wacn", 0xFFFFF, 5), help: "editor.p25.wacn_help", section: "identity" },
		{ ...optHex("sysid", "editor.p25.sysid", 0xFFF, 3), help: "editor.p25.any_help", section: "identity" },
		{ key: "skipEnc", label: "editor.p25.skip_enc", type: "bool", section: "calls", help: "editor.p25.skip_enc_help" },
		{ key: "holdS", label: "editor.p25.hold", type: "int", min: 0, max: 255, section: "calls", help: "editor.p25.hold_help" },
		{ key: "planOnly", label: "editor.p25.plan_only", type: "bool", section: "roaming", help: "editor.p25.plan_only_help" },
		{ key: "roamDbm", label: "editor.p25.roam_dbm", type: "int", min: -128, max: 127, section: "roaming", help: "editor.p25.roam_dbm_help" },
	],
	classes: [
		{
			cls: 1, name: "sites", group: true, groupLabel: "editor.p25.site_no", groupMax: SITE_GROUP_MAX,
			newEntry: (list) => ({ group: Math.min(SITE_GROUP_MAX, list.reduce((n, e) => Math.max(n, e.group + 1), 0)), rfss: null, site: null, nac: null }),
			decode: (body) => ({
				rfss: u8(body, 0) === P25_UNKNOWN || !body.length ? null : body[0],
				site: u8(body, 1) === P25_UNKNOWN || body.length < 2 ? null : body[1],
				nac: nacField(u16(body, 2), null),
				...(body.length === 3 || (u16(body, 2) && nacField(u16(body, 2), null) == null) ? { nacOpaque: true } : {}),
			}),
			encode: (e, body) => {
				const v = grow(body, e.nac == null ? 2 : 4);
				if (validNac(e.nac) && !e.nacOpaque) put16(v, 2, NAC_SET | e.nac);
				v[0] = e.rfss ?? P25_UNKNOWN;
				v[1] = e.site ?? P25_UNKNOWN;
				return e.nac == null ? clearNac(v, 2) : v;
			},
			fields: [
				{ ...byteOrUnknown("rfss", "editor.p25.rfss"), help: "editor.p25.unknown_help" },
				{ ...byteOrUnknown("site", "editor.p25.site"), help: "editor.p25.unknown_help" },
				entryNac,
			],
		},
		{
			cls: 0, name: "control", group: true, groupLabel: "editor.p25.site_no", groupMax: SITE_GROUP_MAX, control: true,
			legacyHex: "nac",
			newEntry: (list) => ({ group: list[list.length - 1]?.group ?? 0, control: true, iden: 0, chanNo: 0, rxHz: 0, txHz: 0 }),
			decode: (body) => {
				const nac = nacField(u16(body, 10), null);
				return { iden: u16(body, 0) >> 12, chanNo: u16(body, 0) & 0x0FFF, ...(nac == null ? {} : { nac }) };
			},
			encode: (e, body) => {
				const v = clearNac(grow(body, 10), 10);
				put16(v, 0, ((e.iden & 15) << 12) | (e.chanNo & 0x0FFF));
				return v;
			},
			fields: [
				{ key: "rxHz", label: "editor.col.rx", type: "freq" },
				{ key: "txHz", label: "editor.col.tx", type: "freq", zero: true, txOnly: true },
				{ key: "iden", label: "editor.p25.iden", type: "int", min: 0, max: 15 },
				{ key: "chanNo", label: "editor.p25.chan_no", type: "int", min: 0, max: 4095 },
			],
		},
		{
			cls: 2, name: "plan", group: true, groupLabel: "editor.p25.iden", groupMax: 15,
			newEntry: (list) => ({ group: Math.min(15, list.reduce((n, e) => Math.max(n, e.group + 1), 0)), baseHz: 0, spacingHz: 12500, txOffsetHz: 0, bwHz: 12500, tdma: false, slots: 2 }),
			decode: (b) => ({
				baseHz: u32(b, 0), spacingHz: u32(b, 4), txOffsetHz: u32(b, 8) | 0, bwHz: u32(b, 12), tdma: u8(b, 16) === 1,
				slots: u8(b, 16) === 1 ? u8(b, 17) || 2 : 2,
			}),
			encode: (e, body) => {
				const v = grow(body, 18);
				put32(v, 0, e.baseHz);
				put32(v, 4, e.spacingHz);
				put32(v, 8, e.txOffsetHz >>> 0);
				put32(v, 12, e.bwHz);
				v[16] = e.tdma ? 1 : 0;
				v[17] = e.tdma ? e.slots & 0xFF : 0;
				return v;
			},
			fields: [
				{ key: "baseHz", label: "editor.p25.base", type: "freq" },
				{ key: "spacingHz", label: "editor.p25.spacing", type: "int", min: 1, max: 1000000 },
				{ key: "txOffsetHz", label: "editor.p25.tx_offset", type: "int", min: -2147483648, max: 2147483647, txOnly: true },
				{ key: "bwHz", label: "editor.p25.bw", type: "int", min: 0, max: 1000000 },
				{ key: "tdma", label: "editor.p25.tdma", type: "bool" },
				{ key: "slots", label: "editor.p25.slots", type: "int", min: 1, max: 8 },
			],
		},
	],
	secret: null,
	ownedKeys: () => [],
	validate(s, f, entries, problem, features) {
		const sites = entries.filter((e) => e.cls === 1);
		const issue = nacIssue(s);
		if (issue) problem.err("entries", issue.code, issue.params);
		if (sites.some((e) => e.nac != null) && features?.includes("P25_TRUNK") && !features.includes("P25_SITE_NAC"))
			problem.warn("entries", "p25_nac_unsupported");
		const groups = new Set(sites.map((e) => e.group));
		if (groups.size !== sites.length) problem.err("entries", "p25_site_twice");
		const plan = entries.filter((e) => e.cls === 2);
		if (new Set(plan.map((e) => e.group)).size !== plan.length) problem.err("entries", "p25_iden_twice");
		for (const e of entries.filter((x) => x.cls === 0 && x.control)) {
			if (sites.length && !groups.has(e.group)) problem.warn("entries", "p25_ctl_no_site", { site: e.group });
		}
	},
};

export const p25TrunkKind = {
	id: 3,
	feature: "P25_TRUNK",
	systemType: 3,
	contacts: true,
	ownFreqs: false,
	defaultTx: false,
	fallback: true,
	recordFields: ["contact", "rxList", "acceptBadCrc"],
	flags: { noFallback: 0x10 },
	newParams: () => ({ followAll: false }),
	decode: (b) => ({ followAll: (u8(b, 0) & 1) !== 0 }),
	encode: (p, prev) => {
		const v = grow(prev, 1);
		v[0] = (v[0] & ~1) | (p.followAll ? 1 : 0);
		return v;
	},
	fields: () => [{ key: "followAll", label: "editor.p25.follow_all", type: "bool" }],
	validate: (c, p, problem) => tgRange(c, problem),
};
