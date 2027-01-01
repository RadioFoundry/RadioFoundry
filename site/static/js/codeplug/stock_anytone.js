// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Stock AnyTone codeplugs (docs/spec/codeplug-stock-anytone.md): the tables the radio keeps in its
// SPI NAND, read through its PC mode before an install (flasher/anytone.js AnytoneProgram) and filled into the
// editing model (model.js) the way a qdmr import fills it (qdmr.js), with the same note codes. RadioFoundry keeps its
// own codeplug elsewhere in the NAND, so these tables can't be read once it runs.
//
// Each table sits in a pair of 128 KB blocks, one current (section 2); the PC mode's read picks the current block
// itself, so the reader asks for the pair's first. Bitmaps say which zones, channels, lists, scan lists, and contacts
// exist, and the reader reads every one that does, as far as RadioFoundry can hold them (LIMITS): reading a table
// whole would take minutes, a record that exists takes a few reads. An erased radio has every bit set and no zone name
// written: it holds nothing, and nothing more is read.

import { bcd, canStore, CTCSS as STANDARD, nameBytes } from "./fields.js";
import { LIMITS, POWER_NAMES } from "./records.js";

export const BLOCK = 0x20000;
const VALID = [0x55, 0x55, 0xAA, 0xAA], OBSOLETE = [0xAA, 0xAA, 0x55, 0x55];

// Table addresses and sizes (section 3)
export const AT = {
	channels: 0x00800000, nChannels: 4000, chPerPair: 128, chHalf: 64,
	zoneNames: 0x02540000, zoneMembers: 0x01000000, nZones: 250, zoneName: 32, zoneRec: 0x200, zoneSlots: 250,
	ids: 0x02580000, nIds: 250, idRec: 32,
	lists: 0x02980000, nLists: 250, listRec: 0x200, listSlots: 64, listName: 0x100,
	contacts: 0x02680000, nContacts: 10000, perSlot: 1000, contactRec: 100, contactUsed: 0x27,
	scan: 0x01080000, nScan: 250, scanPerPair: 16, scanRec: 0x200, scanUsed: 0xB6, scanName: 0x0F, scanSlots: 50, scanMembers: 0x20,
	name: 16,
};
// The bitmaps (section 3.3): bit set = the zone, channel or list exists; for contacts bit set = free
export const MAP = { zones: 0x024C1300, channels: 0x024C1500, lists: 0x025C0B10, contacts: 0x02640000, scan: 0x024C1340, hidden: 0x024C1360 };
const PAIR = 2 * BLOCK;
const CONTACT_END = 0x4E20;
// The contact's type byte (offset 0): the call type (section 3.6)
export const CONTACT_TYPES = { 0: "private", 1: "group", 2: "all" };
// CTCSS tones by index (0x33: the channel's own tone at 0x10), in 0.1 Hz
export const CTCSS = [625, ...STANDARD.map((f) => Math.round(f * 10))];
const CUSTOM_TONE = 0x33;

const HIGH = Number(Object.keys(POWER_NAMES).find((k) => POWER_NAMES[k] === "High"));
const MID = Number(Object.keys(POWER_NAMES).find((k) => POWER_NAMES[k] === "Mid"));
const LOW = Number(Object.keys(POWER_NAMES).find((k) => POWER_NAMES[k] === "Low"));

const u16 = (b, o) => b[o] | (b[o + 1] << 8);
const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
const bcdBe = (b, o) => bcd(((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0, 8);
const same = (b, o, w) => w.every((x, i) => b[o + i] === x);
export const bit = (b, i) => ((b[i >> 3] >> (i & 7)) & 1) === 1;

// The radio's names are GBK (ASCII is the same in it)
const GBK = (() => { try { return new TextDecoder("gbk"); } catch { return null; } })();

// Text up to the first NUL (or n bytes), decoded as GBK; "" for an erased field, one with control bytes or one that is
// not valid GBK (0xFF is no GBK byte, but some decoders give a character for it). A character a RadioFoundry name can't
// hold (Greek, Cyrillic) is a "?" here, so names the radio would show alike are seen as the same; "" when no letter or
// digit is left beside them
export function text(b, off, n) {
	let end = 0;
	while (end < n && b[off + end] !== 0) end++;
	const raw = b.subarray(off, off + end);
	let ascii = true;
	for (const c of raw) {
		if (c < 0x20 || c === 0x7F || c === 0xFF) return "";
		if (c > 0x7E) ascii = false;
	}
	if (ascii) return String.fromCharCode(...raw).trim();
	// a name cut to the field by bytes can end in half a character: that one goes, the rest is the name
	const s = GBK ? GBK.decode(raw).replace(/(?<=[^\uFFFD])\uFFFD$/, "") : "\uFFFD";
	if (s.includes("\uFFFD")) return "";
	if (canStore(s)) return s.trim();
	const held = [...s].map((ch) => (canStore(ch) ? ch : "?")).join("");
	return /[\p{L}\p{N}]/u.test(held) ? held.trim() : "";
}

// The current block of a pair from the 16 bytes at the end of its first block: the first when it carries the valid
// marker and not the obsolete one, else the second (section 2). The radio's read applies it; the simulated radio too
export function currentBlock(base, tail0) {
	return same(tail0, 12, VALID) && !same(tail0, 8, OBSOLETE) ? base : base + BLOCK;
}

// A tone ("" none, "88.5" CTCSS, "D023N" DCS) from the type (0 off, 1 CTCSS, 2 DCS), the CTCSS index, the DCS word and
// the custom CTCSS; null for one that can't be read
export function tone(type, index, dcs, custom) {
	if (type === 0) return "";
	if (type === 1) {
		const t = index === CUSTOM_TONE ? custom : CTCSS[index];
		return t && t !== 0xFFFF ? (t / 10).toFixed(1) : null;
	}
	if (type === 2) {
		const v = dcs & 0x1FF;
		return `D${((v >> 6) & 7)}${((v >> 3) & 7)}${v & 7}${dcs & 0x200 ? "I" : "N"}`;
	}
	return null;
}

// The fields of a channel's first half (64 bytes), or null when it holds no channel
export function readChannel(r) {
	const rx = bcdBe(r, 0);
	if (rx === null || !rx) return null;
	const off = bcdBe(r, 4) ?? 0;
	const dir = (r[8] >> 6) & 3;
	const talkaround = (r[9] & 0x80) !== 0;
	const type = r[8] & 3;
	const rxHz = rx * 10;
	const recv = { hz: rxHz, tone: tone(r[9] & 3, r[0xB], u16(r, 0xE), u16(r, 0x10)) };
	const send = {
		hz: dir === 0 ? rxHz : dir === 1 ? rxHz + off * 10 : dir === 2 ? rxHz - off * 10 : 0,
		tone: tone((r[9] >> 2) & 3, r[0xA], u16(r, 0xC), u16(r, 0x10)),
	};
	// the channel as the radio uses it with talkaround or reverse on (spec section 4)
	const analog = type === 0 || type === 2;
	const reverse = (r[9] & 0x10) !== 0 && analog;
	const differ = (send.hz !== 0 && send.hz !== recv.hz) || (analog && send.tone !== recv.tone);
	const [a, b] = talkaround ? [recv, recv] : reverse ? [send, recv] : [recv, send];
	return {
		name: text(r, 0x23, 17), rxHz: a.hz, txHz: b.hz, rxTone: a.tone, txTone: b.tone, type,
		changed: !differ ? "" : talkaround ? "talkaround" : reverse ? "reverse" : "",
		power: (r[8] >> 2) & 3, wide: ((r[8] >> 4) & 3) !== 0,
		rxOnly: (r[9] & 0x20) !== 0, contact: u32(r, 0x14), radioId: r[0x18], rxList: r[0x1C], scanList: r[0x1B],
		colorCode: r[0x20] & 0x0F, timeslot: r[0x21] & 1 ? 2 : 1,
	};
}

export function readContact(r) {
	const type = CONTACT_TYPES[r[0]];
	const id = bcdBe(r, 0x23);
	if (!type || id === null) return null;
	return { name: text(r, 1, 17) || String(id), type, id };
}

// Every zone, channel, RX group list, contact, scan list, and radio ID the radio holds, read through read(addr, n) (bytes
// from the radio's memory; the PC mode reads them), up to what RadioFoundry holds of each: the ones a zone, a scan list,
// or a channel refers to first, then the rest in number order. onBytes(done, total): total grows as the tables are found.
// found: how many channels, contacts, and lists the radio has, so a conversion can say what it leaves out
export async function readAnytone(read, onBytes = () => {}) {
	let done = 0, total = 0;
	const plan = (n) => { total += n; onBytes(done, total); };
	const get = async (addr, n) => {
		const b = await read(addr, n);
		done += n;
		onBytes(done, total);
		return b;
	};
	const set = (map, n) => [...Array(n).keys()].filter((i) => bit(map, i));
	// the ones in `first`, then the others, at most max, in number order
	const choose = (first, others, max) => {
		const pick = new Set(first.slice(0, max));
		for (const i of others) {
			if (pick.size >= max) break;
			pick.add(i);
		}
		return [...pick].sort((a, b) => a - b);
	};

	plan(Math.ceil(AT.nZones / 8) + AT.nChannels / 8);
	const zoneSet = await get(MAP.zones, Math.ceil(AT.nZones / 8));
	const chSet = await get(MAP.channels, AT.nChannels / 8);
	// an erased radio has every bit set: a zone needs a written name too. One that can't be read gets a default
	const zones = [];
	const named = set(zoneSet, AT.nZones);
	plan(named.length * AT.zoneName);
	for (const z of named) {
		const b = await get(AT.zoneNames + z * AT.zoneName, AT.zoneName);
		if (b[0] !== 0xFF) zones.push({ index: z, name: text(b, 0, 17) || `Zone ${z + 1}` });
	}
	const erased = named.length === AT.nZones && !zones.length;
	plan(zones.length * AT.zoneSlots * 2);
	for (const z of zones) {
		const r = await get(AT.zoneMembers + z.index * AT.zoneRec, AT.zoneSlots * 2);
		z.channels = [];
		for (let i = 0; i < AT.zoneSlots; i++) {
			const n = u16(r, 2 * i);
			if (n < AT.nChannels && bit(chSet, n)) z.channels.push(n);
		}
	}

	if (zones.length) {
		plan(Math.ceil(AT.nZones / 8));
		const hidden = await get(MAP.hidden, Math.ceil(AT.nZones / 8));
		for (const z of zones) z.hidden = bit(hidden, z.index);
	}

	// A scan list is a set of channels; RadioFoundry scans a zone's, so the conversion makes zones of them
	plan(Math.ceil(AT.nScan / 8));
	const scanSet = await get(MAP.scan, Math.ceil(AT.nScan / 8));
	const scanIdx = erased ? [] : set(scanSet, AT.nScan);
	const scanLists = [];
	plan(scanIdx.length * AT.scanUsed);
	for (const i of scanIdx) {
		const base = AT.scan + Math.floor(i / AT.scanPerPair) * PAIR;
		const r = await get(base + (i % AT.scanPerPair) * AT.scanRec, AT.scanUsed);
		const members = [];
		for (let k = 0; k < AT.scanSlots; k++) {
			const n = u16(r, AT.scanMembers + 2 * k);
			if (n < AT.nChannels && bit(chSet, n)) members.push(n);
		}
		const name = text(r, AT.scanName, 17);
		if (members.length) scanLists.push({ index: i, name: name || `Scan List ${i + 1}`, channels: members });
	}

	const present = erased ? [] : set(chSet, AT.nChannels);
	const channelsOf = (rows) => rows.flatMap((x) => x.channels).sort((a, b) => a - b);
	const wanted = choose([...new Set([...channelsOf(zones), ...channelsOf(scanLists)])], present, LIMITS.channels);
	plan(wanted.length * AT.chHalf);
	const channels = [];
	for (const n of wanted) {
		const base = AT.channels + Math.floor(n / AT.chPerPair) * PAIR;
		const c = readChannel(await get(base + (n % AT.chPerPair) * AT.chHalf, AT.chHalf));
		if (c) channels.push({ index: n, ...c });
	}
	const found = { channels: present.length, contacts: 0, lists: 0 };

	const digital = channels.filter((c) => c.type !== 0);
	plan(Math.ceil(AT.nLists / 8));
	const listSet = await get(MAP.lists, Math.ceil(AT.nLists / 8));
	const listsHere = erased ? [] : set(listSet, AT.nLists);
	// the radio drops a channel's reference to a list that doesn't exist
	const listRefs = [...new Set(digital.map((c) => c.rxList))].filter((i) => i < AT.nLists && bit(listSet, i));
	const listIdx = choose(listRefs, listsHere, LIMITS.rxLists);
	const lists = [];
	plan(listIdx.length * (AT.listSlots * 4 + 17));
	for (const i of listIdx) {
		const r = await get(AT.lists + i * AT.listRec, AT.listSlots * 4);
		const nm = await get(AT.lists + i * AT.listRec + AT.listName, 17);
		const contacts = [];
		for (let k = 0; k < AT.listSlots; k++) {
			const x = u32(r, 4 * k);
			if (x >= CONTACT_END) break;
			contacts.push(x);
		}
		// the lists have a block of their own: one never written has every bit set and no names
		if (nm[0] === 0xFF && !contacts.length) continue;
		lists.push({ index: i, name: text(nm, 0, 17) || `Group List ${i + 1}`, contacts });
	}
	found.lists = lists.length ? listsHere.length : 0;

	plan(AT.nContacts / 8);
	const free = await get(MAP.contacts, AT.nContacts / 8);
	const inUse = [...Array(AT.nContacts).keys()].filter((i) => !bit(free, i));
	found.contacts = inUse.length;
	const contactRefs = [...new Set([...digital.map((c) => c.contact), ...lists.flatMap((l) => l.contacts)])]
		.filter((i) => i < AT.nContacts && !bit(free, i));
	const contactIdx = choose(contactRefs, inUse, LIMITS.contacts);
	const contacts = [];
	plan(contactIdx.length * AT.contactUsed);
	for (const i of contactIdx) {
		const base = AT.contacts + Math.floor(i / AT.perSlot) * PAIR;
		const c = readContact(await get(base + (i % AT.perSlot) * AT.contactRec, AT.contactUsed));
		if (c) contacts.push({ index: i, ...c });
	}

	// The radio IDs the channels use. The radio's is the one most digital channels use: an analog channel has a number
	// too, which says nothing
	const uses = new Map(channels.map((c) => [c.radioId, 0]));
	for (const c of digital) uses.set(c.radioId, uses.get(c.radioId) + 1);
	const idList = [...uses.keys()].filter((i) => i < AT.nIds).sort((a, b) => a - b);
	const ids = new Map();
	plan(idList.length * AT.idRec);
	for (const i of idList) {
		const r = await get(AT.ids + i * AT.idRec, AT.idRec);
		const id = bcdBe(r, 0);
		if (id && id <= 16776415) ids.set(i, { dmrId: id, name: text(r, 5, 17) });
	}
	const idIdx = [...ids.keys()].sort((a, b) => uses.get(b) - uses.get(a))[0];
	const radio = ids.get(idIdx) ?? { dmrId: 0, name: "" };
	return { zones, channels, lists, contacts, scanLists, ids, radio, found };
}

// The model filled from what readAnytone read, as importQdmr fills it: {counts, notes}. Every table the stock codeplug
// has is replaced; DTMF contacts and APRS configurations are emptied, the VFOs lose their references. Where the
// codeplug has no counterpart: a scan list becomes a zone (RadioFoundry scans a zone's channels) unless a zone has the
// same channels, a hidden zone is an ordinary one, a zone of more than 80 channels is split, channels in no zone go into
// a zone of their own, a channel's other radio ID is the channel's own
export function importAnytone(m, s) {
	const notes = new Map();
	const note = (code, n = 1) => notes.set(code, (notes.get(code) || 0) + n);
	// the name cut to what the field holds, a character never cut in half
	const fit = (t, max) => {
		let out = "";
		for (const ch of t) {
			if (nameBytes(out + ch) > max) break;
			out += ch;
		}
		return out;
	};
	const shorten = (t, max) => {
		if (nameBytes(t) <= max) return t;
		note("shortened");
		return fit(t, max);
	};

	let stockChannels = s.channels.filter((c) => {
		// a corrupt offset can put either side below 0 or past the 8 digits a codeplug holds
		if ([c.rxHz, c.txHz].every((hz) => hz > 0 && hz < 1e9)) return true;
		note("bad_frequency");
		return false;
	});
	if (stockChannels.length > LIMITS.channels) {
		stockChannels = stockChannels.slice(0, LIMITS.channels);
	}
	const left = (found, held, max) => Math.max(found ?? 0, held) - max;
	if (left(s.found?.channels, s.channels.length, LIMITS.channels) > 0) {
		note("too_many_channels", left(s.found?.channels, s.channels.length, LIMITS.channels));
	}
	const mixed = stockChannels.filter((c) => c.type >= 2).length;
	if (mixed) note("mixed_mode", mixed);
	for (const c of stockChannels) if (c.changed) note(c.changed);
	const badTones = stockChannels.filter((c) => c.rxTone === null || c.txTone === null).length;
	if (badTones) note("bad_tone", badTones);

	// a mixed channel transmits in its first mode: A+D (2) in FM, D+A (3) in DMR
	const dmrOf = (c) => c.type === 1 || c.type === 3;
	const listRefs = new Set(stockChannels.filter(dmrOf).map((c) => c.rxList));
	const keep = (rows, max, refs) => {
		if (rows.length <= max) return rows;
		const first = rows.filter((r) => refs.has(r.index)).slice(0, max);
		const set = new Set(first);
		for (const r of rows) {
			if (set.size >= max) break;
			set.add(r);
		}
		return rows.filter((r) => set.has(r));
	};
	const stockLists = keep(s.lists, LIMITS.rxLists, listRefs);
	const listsLost = left(s.found?.lists, s.lists.length, LIMITS.rxLists);
	if (listsLost > 0) note("too_many_rxLists", listsLost);
	const contactRefs = new Set(stockChannels.filter(dmrOf).map((c) => c.contact));
	for (const l of stockLists) for (const x of l.contacts) contactRefs.add(x);
	const validContacts = s.contacts.filter((c) => c.type === "all" || (c.id >= 1 && c.id <= 0xFFFFFF));
	if (validContacts.length < s.contacts.length) note("contact_id", s.contacts.length - validContacts.length);
	const stockContacts = keep(validContacts, LIMITS.contacts, contactRefs);
	const contactsLost = left(s.found?.contacts, s.contacts.length, LIMITS.contacts);
	if (contactsLost > 0) note("too_many_contacts", contactsLost);

	const contactOf = new Map();
	const contacts = stockContacts.map((c, i) => {
		const x = { number: i + 1, name: shorten(c.name, LIMITS.name), id: c.type === "all" ? 0xFFFFFF : c.id, type: c.type, timeslot: 0 };
		contactOf.set(c.index, x);
		return x;
	});
	const listOf = new Map();
	const rxLists = stockLists.map((l, i) => {
		const members = l.contacts.map((n) => contactOf.get(n)).filter(Boolean);
		if (members.length > LIMITS.rxListContacts) note("list_cut");
		const x = { number: i + 1, name: shorten(l.name, LIMITS.name), contacts: members.slice(0, LIMITS.rxListContacts) };
		listOf.set(l.index, x);
		return x;
	});

	// a channel's radio ID, when it is not the radio's own
	const idOf = (c) => {
		const x = s.ids?.get(c.radioId);
		return x && x.dmrId !== s.radio.dmrId ? x.dmrId : 0;
	};
	const channelOf = new Map();
	const channels = stockChannels.map((c, i) => {
		const dmr = dmrOf(c);
		const x = {
			number: i + 1, name: shorten(c.name || `CH ${c.index + 1}`, LIMITS.name), rxHz: c.rxHz, txHz: c.txHz,
			mode: dmr ? "dmr" : "fm", power: [LOW, MID, HIGH, HIGH][c.power], tot: 0,
			rxTone: dmr ? "" : c.rxTone || "", txTone: dmr ? "" : c.txTone || "", bw: dmr ? 12.5 : c.wide ? 25 : 12.5,
			rxOnly: c.rxOnly, allSkip: false, zoneSkip: false, vox: false, squelch: 0,
			colorCode: dmr ? c.colorCode : 0, timeslot: dmr ? c.timeslot : 1,
			contact: dmr ? contactOf.get(c.contact) || null : null, rxList: dmr ? listOf.get(c.rxList) || null : null,
			aprs: null, dmrId: dmr ? idOf(c) : 0, noBeep: false, noEco: false, dmo: false, roam: false, aliasTs1: 0, aliasTs2: 0,
			useLocation: false, lat: 0, lon: 0, sfr: false, sfrA: 0, sfrB: 0,
		};
		channelOf.set(c.index, x);
		return x;
	});

	// Zones in pieces of 80 channels: the radio's own, then one for the channels in none, then the scan lists. rank says
	// what goes first when there are more than the codeplug holds: scan lists, then Other, then the later pieces of a
	// split zone, and the radio's own zones last
	const made = [];
	const addZone = (from, title, list, rank) => {
		const base = shorten(title, LIMITS.name);
		const rows = [...new Set(list.map((n) => channelOf.get(n)).filter(Boolean))];
		for (let i = 0; i < rows.length; i += LIMITS.zoneChannels) {
			made.push({ from, base, rank: rank || (i ? 1 : 0), channels: rows.slice(i, i + LIMITS.zoneChannels) });
		}
	};
	for (const z of s.zones) addZone(z, z.name, z.channels, 0);
	const inZone = new Set(s.zones.flatMap((z) => z.channels));
	const loose = stockChannels.filter((c) => !inZone.has(c.index)).map((c) => c.index);
	addZone(loose, "Other", loose, 2);
	// a scan list with exactly the channels of a zone the codeplug has room for adds nothing
	const key = (x) => [...new Set(x.channels)].sort((a, b) => a - b).join();
	const zoneKeys = new Set(made.filter((z) => z.rank === 0).slice(0, LIMITS.zones).map((z) => key(z.from)));
	const scanLists = (s.scanLists ?? []).filter((l) => !zoneKeys.has(key(l)));
	const repeats = (s.scanLists ?? []).length - scanLists.length;
	if (repeats) note("scan_repeats", repeats);
	for (const l of scanLists) addZone(l, l.name, l.channels, 3);
	const kept = new Set([...made].sort((a, b) => a.rank - b.rank).slice(0, LIMITS.zones));
	const pieces = made.filter((z) => kept.has(z));
	if (made.length > pieces.length) note("too_many_zones", made.length - pieces.length);

	// what the notes say was made counts only what was kept
	const piecesOf = new Map();
	for (const z of pieces) piecesOf.set(z.from, (piecesOf.get(z.from) || 0) + 1);
	const split = s.zones.filter((z) => piecesOf.get(z) > 1).length;
	if (split) note("zone_split", split);
	const hidden = s.zones.filter((z) => z.hidden && piecesOf.has(z)).length;
	if (hidden) note("zone_hidden", hidden);
	const placed = pieces.filter((z) => z.from === loose).reduce((n, z) => n + z.channels.length, 0);
	if (placed) note("unzoned", placed);
	const scanZones = scanLists.filter((l) => piecesOf.has(l)).length;
	if (scanZones) note("scan_zones", scanZones);

	// a name is never used twice: a later one is numbered, past the names the radio's own zones have
	const own = new Set(pieces.filter((z) => z.rank === 0).map((z) => z.base));
	const taken = new Set();
	const zones = pieces.map(({ base, channels }) => {
		let name = base;
		for (let k = 2; taken.has(name) || (name !== base && own.has(name)); k++) {
			name = `${fit(base, LIMITS.name - String(k).length - 1)} ${k}`;
		}
		taken.add(name);
		return { name, channels, slot: null };
	});

	Object.assign(m, { channels, contacts, rxLists, zones, dtmfContacts: [], aprs: [] });
	for (const v of m.vfo) if (v) Object.assign(v, { contact: null, rxList: null, aprs: null });
	const g = m.general;
	if (s.radio.dmrId) g.dmrId = s.radio.dmrId;
	if (s.radio.name) g.radioName = shorten(s.radio.name, LIMITS.radioName);

	const counts = { channels: channels.length, contacts: contacts.length, rxLists: rxLists.length, zones: zones.length };
	return { counts, notes: [...notes].map(([code, n]) => ({ code, n })) };
}
