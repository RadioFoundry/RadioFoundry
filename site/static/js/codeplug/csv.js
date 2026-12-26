// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug tables as CSV (RFC 4180): one file per table, a header row of fixed English names, references by name
// (a channel's contact, a zone's channels). Import matches rows to the records already there by number, then by
// name, so references from other tables follow an edited record; records missing from the file are removed and
// their references cleared. A file may hold only some columns: the others keep their values. Problems come back as
// {row, column, code, params}, and the page words them.

import { parseFreq, parseTone, mhz } from "./fields.js";
import { LIMITS, POWER_NAMES, CALL_TYPES, validDtmf } from "./records.js";
import { newChannel, newContact, remove, assignNumbers } from "./model.js";

// --- RFC 4180 ---

// Rows of fields. The delimiter is the first of , ; or tab found outside quotes in the first line (Excel writes ;
// in locales with a decimal comma). A leading byte order mark is dropped; blank lines are skipped.
export function parse(text) {
	text = String(text).replace(/^﻿/, "");
	const delim = sniff(text);
	const rows = [];
	let row = [], field = "", quoted = false, i = 0, any = false;
	const endField = () => {
		row.push(field);
		field = "";
	};
	const endRow = () => {
		endField();
		if (row.length > 1 || row[0] !== "" || any) rows.push(row);
		row = [];
		any = false;
	};
	while (i < text.length) {
		const c = text[i];
		if (quoted) {
			if (c === '"') {
				if (text[i + 1] === '"') {
					field += '"';
					i++;
				} else quoted = false;
			} else field += c;
		} else if (c === '"' && field === "") {
			quoted = true;
			any = true;
		} else if (c === delim) endField();
		else if (c === "\r" || c === "\n") {
			if (c === "\r" && text[i + 1] === "\n") i++;
			endRow();
		} else field += c;
		i++;
	}
	if (field !== "" || row.length || any) endRow();
	return rows;
}

function sniff(text) {
	let quoted = false;
	for (const c of text) {
		if (c === '"') quoted = !quoted;
		else if (!quoted && (c === "," || c === ";" || c === "\t")) return c;
		else if (!quoted && (c === "\n" || c === "\r")) break;
	}
	return ",";
}

// Whether text GBK reads is Chinese: at least half of its two-byte characters are punctuation or GB2312's first level,
// the common ones (lead byte 0xA1-0xA9 or 0xB0-0xD7, second byte from 0xA1). Two accented small letters in a row
// ("Estação") and one before a plain letter ("Zürich") read as rare characters. Two accented capitals ("ESTAÇÃO") read
// as a common one, so a character that could be those, alone in a word of plain letters, isn't counted as common
function isChinese(bytes) {
	const letter = (b) => (b >= 0x41 && b <= 0x5A) || (b >= 0x61 && b <= 0x7A);
	const capital = (b) => b >= 0xC0 && b <= 0xDF && b !== 0xD7;	// or ß, which has no capital
	let common = 0, all = 0;
	for (let i = 0; i + 1 < bytes.length; i++) {
		const lead = bytes[i];
		if (lead <= 0x80) continue;
		const before = bytes[i - 1] ?? 0, next = bytes[++i], after = bytes[i + 1] ?? 0;
		all++;
		if (capital(lead) && capital(next) && before < 0x80 && after < 0x80 && (letter(before) || letter(after))) continue;
		if (((lead >= 0xA1 && lead <= 0xA9) || (lead >= 0xB0 && lead <= 0xD7)) && next >= 0xA1) common++;
	}
	return common * 2 >= all;
}

// A CSV file's text. UTF-8 when the file is valid UTF-8, starts with its byte order mark, or most of what isn't
// ASCII is valid UTF-8 (a program can cut a long name in the middle of a character); else what a spreadsheet saves
// in the system's code page: GBK (Chinese) or Windows-1252 (Western)
export function decodeText(bytes) {
	try {
		return new TextDecoder("utf-8", { fatal: true }).decode(bytes);
	} catch { /* not all valid UTF-8 */ }
	const text = new TextDecoder("utf-8").decode(bytes);
	if (bytes[0] === 0xEF && bytes[1] === 0xBB && bytes[2] === 0xBF) return text;
	const bad = text.split("\uFFFD").length - 1;
	let good = 0;
	for (const c of text) if (c > "\x7F" && c !== "\uFFFD") good++;
	if (good > 2 * bad) return text;
	try {
		const gbk = new TextDecoder("gbk", { fatal: true }).decode(bytes);
		if (isChinese(bytes)) return gbk;
	} catch { /* not GBK */ }
	// Windows-1252 text hardly ever holds valid UTF-8 characters
	if (good >= bad) return text;
	return new TextDecoder("windows-1252").decode(bytes);
}

export function stringify(rows) {
	const cell = (v) => {
		const s = v == null ? "" : String(v);
		return /[",\r\n]|^\s|\s$/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
	};
	return rows.map((r) => r.map(cell).join(",")).join("\r\n") + "\r\n";
}

// --- Values ---

const YES = new Set(["yes", "y", "true", "1", "on", "x"]);
const NO = new Set(["no", "n", "false", "0", "off", ""]);

class Bad extends Error {
	constructor(code, params = {}) {
		super(code);
		Object.assign(this, { code, params });
	}
}

const asBool = (s) => {
	const v = s.trim().toLowerCase();
	if (YES.has(v)) return true;
	if (NO.has(v)) return false;
	throw new Bad("bad_bool");
};
const yesNo = (v) => (v ? "Yes" : "No");

const asInt = (lo, hi, blank) => (s) => {
	s = s.trim();
	if (s === "" && blank !== undefined) return blank;
	const n = Number(s);
	if (!Number.isInteger(n) || n < lo || n > hi) throw new Bad("range", { min: lo, max: hi });
	return n;
};

const asNum = (lo, hi) => (s) => {
	s = s.trim().replace(",", ".");
	if (s === "") return 0;
	const n = Number(s);
	if (!Number.isFinite(n) || n < lo || n > hi) throw new Bad("range", { min: lo, max: hi });
	return n;
};

const asName = (max, required = true) => (s) => {
	s = s.trim();
	if (required && !s) throw new Bad("no_name");
	if (s.length > max) throw new Bad("too_long", { max });
	return s;
};

const asFreq = (blank) => (s) => {
	if (blank !== undefined && !s.trim()) return blank;
	const hz = parseFreq(s.trim().replace(",", "."));
	if (hz === null) throw new Bad("bad_freq");
	return hz;
};

const asTone = (s) => {
	const v = parseTone(s.trim().replace(",", "."));
	if (v === null) throw new Bad("bad_tone");
	return v;
};

const asId = (s) => {
	s = s.trim();
	if (s === "" || s === "0") return 0;
	const n = Number(s);
	if (!Number.isInteger(n) || n < 1 || n > 0xFFFFFF) throw new Bad("id_range");
	return n;
};

// One of a few words (case-insensitive), or a number in range; a blank cell is the default
const asWord = (words, dflt, lo, hi) => (s) => {
	const v = s.trim().toLowerCase();
	if (!v) return dflt;
	for (const [k, w] of Object.entries(words)) if (w.toLowerCase() === v) return isNaN(Number(k)) ? k : Number(k);
	if (lo !== undefined && /^\d+$/.test(v) && Number(v) >= lo && Number(v) <= hi) return Number(v);
	throw new Bad("bad_value", { value: s.trim(), allowed: Object.values(words).join(", ") });
};

const POWER = { ...POWER_NAMES };
const powerText = (n) => POWER_NAMES[n] || String(n);
const MODES = { fm: "FM", dmr: "DMR" };
// The words a CPS writes under Channel Type. Read only: in MODES they would become a channel's mode and go into exports
const CPS_MODES = new Map([["analog", "fm"], ["digital", "dmr"]]);
const asMode = (s) => CPS_MODES.get(s.trim().toLowerCase()) ?? asWord(MODES, "fm")(s);
const TYPES = Object.fromEntries(CALL_TYPES.map((k) => [k, k[0].toUpperCase() + k.slice(1)]));

// --- References by name ---

// A record's name in a file: its name, or "#n" when the name can't stand for it (another record has it, or it holds
// the member list separator or looks like "#n" itself)
function refText(x, list) {
	if (x == null) return "";
	if (typeof x === "number") return `#${x}`;
	const plain = !x.name.includes(SEP) && !/^#\d+$/.test(x.name.trim()) && list.filter((y) => y.name === x.name).length === 1;
	return plain || !x.number ? x.name : `#${x.number}`;
}

function findRef(text, list) {
	const s = text.trim();
	if (!s) return null;
	const num = /^#(\d+)$/.exec(s);
	if (num) {
		const n = Number(num[1]);
		const hit = list.find((x) => x.number === n);
		if (!hit) throw new Bad("unknown_ref", { name: s });
		return hit;
	}
	const hits = list.filter((x) => x.name === s);
	if (hits.length === 1) return hits[0];
	const loose = hits.length ? hits : list.filter((x) => x.name.toLowerCase() === s.toLowerCase());
	if (loose.length === 1) return loose[0];
	throw new Bad(loose.length ? "ambiguous_ref" : "unknown_ref", { name: s });
}

const SEP = "|";

function refsText(list, pool) {
	return list.map((x) => refText(x, pool)).join(SEP);
}

// Member lists: problems for the names that don't resolve, the rest kept
function findRefs(text, pool, max, bad) {
	const out = [];
	for (const part of text.split(SEP)) {
		if (!part.trim()) continue;
		try {
			out.push(findRef(part, pool));
		} catch (e) {
			bad(e);
		}
	}
	if (out.length > max) {
		bad(new Bad("too_many", { max, count: out.length }));
		out.length = max;
	}
	return out;
}

// --- Tables ---

// A column: header, other names a file may use, get(record, model) -> text, set(record, text, model, bad)
const c = (header, key, put, get = (r) => r[key] ?? "", aliases = []) => ({
	header, aliases, key,
	get,
	set: (r, s) => {
		r[key] = put(s);
	},
});

const ref = (header, key, table, aliases = []) => ({
	header, aliases, key,
	get: (r, m) => refText(r[key], m[table]),
	set: (r, s, m) => {
		r[key] = findRef(s, m[table]);
	},
});

const NUMBER = (max) => ({ header: "Number", aliases: ["No", "#", "Index"], key: "number", get: (r) => r.number ?? "", set: (r, s) => {
	r.number = asInt(1, max, null)(s);
} });

export const TABLES = {
	contacts: {
		file: "contacts.csv",
		columns: [
			NUMBER(LIMITS.contacts),
			c("Name", "name", asName(LIMITS.name), undefined, ["Contact Name", "Contact"]),
			c("ID", "id", asInt(1, 0xFFFFFF), undefined, ["DMR ID", "Call ID", "Radio ID", "TG", "Talkgroup"]),
			c("Call Type", "type", asWord(TYPES, "group"), (r) => TYPES[r.type], ["Type"]),
			c("Timeslot", "timeslot", asInt(0, 2, 0), (r) => r.timeslot || "", ["TS", "Timeslot Override"]),
		],
		create: () => newContact(),
		required: ["name", "id"],
	},
	rxLists: {
		file: "rx-group-lists.csv",
		columns: [
			NUMBER(LIMITS.rxLists),
			c("Name", "name", asName(LIMITS.name), undefined, ["Group List", "RX Group List"]),
			{ header: "Contacts", aliases: ["Members", "Talkgroups"], key: "contacts", get: (r, m) => refsText(r.contacts, m.contacts),
				set: (r, s, m, bad) => {
					r.contacts = findRefs(s, m.contacts, LIMITS.rxListContacts, bad);
				} },
		],
		create: () => ({ number: null, name: "", contacts: [] }),
		required: ["name", "contacts"],
	},
	dtmfContacts: {
		file: "dtmf-contacts.csv",
		columns: [
			NUMBER(LIMITS.dtmfContacts),
			c("Name", "name", asName(LIMITS.name)),
			c("Code", "code", (s) => {
				s = s.trim().toUpperCase();
				if (!validDtmf(s)) throw new Bad("bad_dtmf");
				return s;
			}, undefined, ["DTMF", "DTMF Code", "Number String"]),
		],
		create: () => ({ number: null, name: "", code: "" }),
		required: ["name", "code"],
	},
	aprs: {
		file: "aprs.csv",
		columns: [
			NUMBER(LIMITS.aprs),
			c("Name", "name", asName(LIMITS.aprsName)),
			c("SSID", "ssid", asInt(0, 15, 0)),
			c("Path 1", "path1", path, undefined, ["Path1"]),
			c("Path 2", "path2", path, undefined, ["Path2"]),
			c("Symbol Table", "symTable", (s) => char(s, "/")),
			c("Symbol", "symCode", (s) => char(s, ">"), undefined, ["Symbol Code"]),
			c("Comment", "comment", asName(LIMITS.aprsComment, false)),
			c("TX Frequency (MHz)", "txHz", asFreq(0), (r) => (r.txHz ? mhz(r.txHz) : ""), ["TX Frequency", "Frequency"]),
			c("300 Baud", "baud300", asBool, (r) => yesNo(r.baud300)),
			c("Fixed Position", "useFixed", asBool, (r) => yesNo(r.useFixed), ["Use Fixed Position"]),
			c("Latitude", "lat", asNum(-90, 90), (r) => coordText(r.lat)),
			c("Longitude", "lon", asNum(-180, 180), (r) => coordText(r.lon)),
			c("QSY", "qsy", asBool, (r) => yesNo(r.qsy)),
			c("Silent", "silent", asBool, (r) => yesNo(r.silent)),
			c("Ambiguity", "ambiguity", asInt(0, 4, 0), undefined, ["Position Ambiguity"]),
		],
		create: () => ({
			number: null, name: "", ssid: 0, lat: 0, lon: 0, path1: "", path2: "", symTable: "/", symCode: ">", comment: "",
			txHz: 0, baud300: false, useFixed: false, qsy: false, silent: false, ambiguity: 0,
		}),
		required: ["name"],
	},
	channels: {
		file: "channels.csv",
		columns: [
			NUMBER(LIMITS.channels),
			c("Name", "name", asName(LIMITS.name), undefined, ["Channel Name", "Channel"]),
			c("Mode", "mode", asMode, (r) => MODES[r.mode], ["Channel Mode", "Channel Type", "Type"]),
			c("RX Frequency (MHz)", "rxHz", asFreq(), (r) => mhz(r.rxHz), ["RX Frequency", "RX Freq", "Receive Frequency", "RX"]),
			c("TX Frequency (MHz)", "txHz", asFreq(), (r) => mhz(r.txHz), ["TX Frequency", "TX Freq", "Transmit Frequency", "TX"]),
			c("Power", "power", asWord(POWER, 0, 0, 10), (r) => powerText(r.power), ["TX Power"]),
			// the timeout rounds up to the 15 s steps the record stores, as the editor shows it
			c("Timeout (s)", "tot", (s) => Math.ceil(asInt(0, 3825, 0)(s) / 15) * 15, undefined, ["Timeout", "TOT"]),
			c("Bandwidth (kHz)", "bw", (s) => {
				const v = s.trim().replace(",", ".").replace(/\s*khz$/i, "");
				if (v === "" || v === "12.5") return 12.5;
				if (v === "25") return 25;
				throw new Bad("bad_value", { value: s.trim(), allowed: "12.5, 25" });
			}, undefined, ["Bandwidth", "BW"]),
			c("RX Tone", "rxTone", asTone, undefined, ["RX CTCSS/DCS", "Decode", "RX CTCSS"]),
			c("TX Tone", "txTone", asTone, undefined, ["TX CTCSS/DCS", "Encode", "TX CTCSS"]),
			c("Squelch", "squelch", asInt(0, 21, 0)),
			c("Color Code", "colorCode", asInt(0, 15, 1), undefined, ["CC", "Colour Code"]),
			c("Timeslot", "timeslot", asInt(1, 2, 1), undefined, ["TS", "Time Slot", "Slot"]),
			ref("TX Contact", "contact", "contacts", ["Contact"]),
			ref("RX Group List", "rxList", "rxLists", ["Group List", "RX List"]),
			ref("APRS", "aprs", "aprs", ["APRS Configuration"]),
			c("DMR ID", "dmrId", asId, (r) => r.dmrId || "", ["Channel DMR ID"]),
			c("RX Only", "rxOnly", asBool, (r) => yesNo(r.rxOnly)),
			c("All Skip", "allSkip", asBool, (r) => yesNo(r.allSkip), ["Scan Skip"]),
			c("Zone Skip", "zoneSkip", asBool, (r) => yesNo(r.zoneSkip)),
			c("VOX", "vox", asBool, (r) => yesNo(r.vox)),
			c("Tone Burst", "toneBurst", asBool, (r) => yesNo(r.toneBurst), ["1750 Hz"]),
			c("No Beep", "noBeep", asBool, (r) => yesNo(r.noBeep)),
			c("No Eco", "noEco", asBool, (r) => yesNo(r.noEco)),
			c("DMO", "dmo", asBool, (r) => yesNo(r.dmo)),
			c("Accept Invalid CRC", "acceptBadCrc", asBool, (r) => yesNo(r.acceptBadCrc)),
			c("Roaming", "roam", asBool, (r) => yesNo(r.roam)),
			c("Talker Alias TS1", "aliasTs1", asInt(0, 3, 0)),
			c("Talker Alias TS2", "aliasTs2", asInt(0, 3, 0)),
			c("Use Location", "useLocation", asBool, (r) => yesNo(r.useLocation)),
			c("Latitude", "lat", asNum(-90, 90), (r) => coordText(r.lat)),
			c("Longitude", "lon", asNum(-180, 180), (r) => coordText(r.lon)),
			c("SFR", "sfr", asBool, (r) => yesNo(r.sfr)),
			c("SFR A", "sfrA", asInt(0, 255, 0)),
			c("SFR B", "sfrB", asInt(0, 255, 0)),
		],
		create: () => newChannel(),
		required: ["name", "rxHz"],
		// a Mode the file gives that can't be read as FM or DMR skips a new row, rather than making it an FM channel
		strict: ["mode"],
		// A new channel the file gave no TX frequency transmits where it listens, never on the blank channel's default.
		// With a TX cell that can't be read it is receive only, as a CHIRP row without a usable transmit frequency is
		fresh: (r, set, bad) => {
			if (set.has("txHz")) return;
			r.txHz = r.rxHz;
			if (bad.has("txHz")) r.rxOnly = true;
		},
	},
	zones: {
		file: "zones.csv",
		columns: [
			c("Name", "name", asName(LIMITS.name), undefined, ["Zone Name", "Zone"]),
			{ header: "Channels", aliases: ["Members", "Channel Members"], key: "channels", get: (r, m) => refsText(r.channels, m.channels),
				set: (r, s, m, bad) => {
					r.channels = findRefs(s, m.channels, LIMITS.zoneChannels, bad);
				} },
		],
		create: () => ({ name: "", channels: [], slot: null }),
		required: ["name", "channels"],
	},
};

// Import order for several tables at once: what a table refers to comes first
export const ORDER = ["contacts", "rxLists", "dtmfContacts", "aprs", "channels", "zones"];

function path(s) {
	s = s.trim().toUpperCase();
	if (s && !/^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$/.test(s)) throw new Bad("bad_path");
	return s;
}

function char(s, dflt) {
	const v = s.trim();
	if (!v) return dflt;
	if (v.length !== 1 || v.charCodeAt(0) > 0x7E) throw new Bad("bad_value", { value: v, allowed: "one character" });
	return v;
}

function coordText(x) {
	return x ? Number(x).toFixed(4).replace(/\.?0+$/, "") : "";
}

// --- Export ---

// M17 contacts have no column in the contacts CSV (a callsign is no DMR ID): left out, and counted for the page to say
export const leftOut = (m, table) => (table === "contacts" ? m.contacts.filter((c) => c.type === "m17").length : 0);

export function exportTable(m, table) {
	const spec = TABLES[table];
	return stringify([spec.columns.map((x) => x.header), ...m[table].filter((r) => r.type !== "m17").map((r) => spec.columns.map((x) => x.get(r, m)))]);
}

// --- Import ---

const norm = (s) => String(s).toLowerCase().replace(/\(.*?\)/g, "").replace(/[^a-z0-9#]/g, "");

// The columns a header row names: [{column, index}], plus the headers not recognized
function mapHeader(spec, head) {
	const found = [], unknown = [];
	const used = new Set();
	head.forEach((hname, index) => {
		const n = norm(hname);
		const col = spec.columns.find((x) => !used.has(x) && [x.header, ...x.aliases].some((a) => norm(a) === n));
		if (col) {
			used.add(col);
			found.push({ col, index });
		} else if (n) unknown.push(hname.trim());
	});
	return { found, unknown };
}

// Which table a header row is for: the one whose columns it names most, among those whose required columns it has
export function detect(text) {
	const head = parse(text)[0] || [];
	let best = null, score = 0;
	for (const [table, spec] of Object.entries(TABLES)) {
		const { found } = mapHeader(spec, head);
		const keys = new Set(found.map((f) => f.col.key));
		if (!spec.required.every((k) => keys.has(k))) continue;
		if (found.length > score) {
			best = table;
			score = found.length;
		}
	}
	return best;
}

// Import one table's CSV into m (changed in place). Returns {table, added, updated, removed, problems, unknown}
// or throws Bad("not_a_table") when no table's columns match.
export function importTable(m, text, table = detect(text)) {
	if (!table) throw new Bad("not_a_table");
	const spec = TABLES[table];
	const rows = parse(text);
	const { found, unknown } = mapHeader(spec, rows[0] || []);
	const problems = [];
	const keys = new Set(found.map((f) => f.col.key));
	const hasNumber = keys.has("number");
	// M17 contacts have no row in the contacts file (exportTable leaves them out): an import leaves them as they are
	const keep = (x) => table === "contacts" && x.type === "m17";
	const kept = m[table].filter(keep);
	const old = m[table].filter((x) => !keep(x));
	const taken = new Set();
	const out = [];
	let added = 0, updated = 0;
	for (let i = 1; i < rows.length; i++) {
		const row = rows[i];
		if (row.every((v) => !v.trim())) continue;
		const cell = (key) => {
			const f = found.find((x) => x.col.key === key);
			return f ? row[f.index] ?? "" : undefined;
		};
		// the record this row stands for: same number, else same name, else a new one
		let rec = null;
		const nText = hasNumber ? cell("number").trim() : "";
		if (nText) rec = old.find((x) => !taken.has(x) && String(x.number) === nText) || null;
		const nameText = (cell("name") ?? "").trim();
		if (!rec && nameText) rec = old.find((x) => !taken.has(x) && x.name === nameText) || null;
		const fresh = !rec;
		if (fresh) rec = spec.create();
		else taken.add(rec);
		const work = { ...rec };
		let skip = false;
		const set = new Set(), bad = new Set();	// the columns this row gave a value, and those it gave a bad one
		for (const { col, index } of found) {
			try {
				col.set(work, row[index] ?? "", m, (e) => problems.push({ row: i + 1, column: col.header, code: e.code, params: e.params }));
				set.add(col.key);
			} catch (e) {
				if (!(e instanceof Bad)) throw e;
				bad.add(col.key);
				// a new record without a usable required value (name, frequency, ID) would only be a default; skip it.
				// A strict column may be missing or blank, but a bad value in it skips a new record too
				const lost = fresh && (spec.required.includes(col.key) || !!spec.strict?.includes(col.key));
				problems.push({ row: i + 1, column: col.header, code: e.code, params: e.params, skipped: lost });
				skip ||= lost;
			}
		}
		if (!skip && !work.name) {
			problems.push({ row: i + 1, column: "Name", code: "no_name", params: {}, skipped: true });
			skip = true;
		}
		if (skip) continue;
		if (fresh && spec.fresh) spec.fresh(work, set, bad);
		Object.assign(rec, work);
		if (fresh) added++;
		else updated++;
		out.push(rec);
	}
	const gone = old.filter((x) => !taken.has(x));
	remove(m, table, gone);
	m[table] = [...out, ...kept];
	// rows the file numbered twice keep the first; the rest get free numbers, never a kept record's
	if (table !== "zones") assignNumbers(out, LIMITS[table], table === "contacts" ? [...(m.keptContacts ?? []), ...kept.map((x) => x.number)] : null);
	if (out.length + kept.length > LIMITS[table]) problems.push({ row: 0, column: "", code: "too_many", params: { max: LIMITS[table], count: out.length + kept.length } });
	return { table, added, updated, removed: gone.length, problems, unknown };
}

// Several tables (the .zip export): [{name, text}] in dependency order. Files that match no table are listed.
export function importAll(m, files) {
	const results = [], skipped = [];
	const tagged = files.map((f) => ({ ...f, table: detect(f.text) }));
	for (const table of ORDER) for (const f of tagged.filter((x) => x.table === table)) results.push({ name: f.name, ...importTable(m, f.text, table) });
	for (const f of tagged) if (!f.table) skipped.push(f.name);
	return { results, skipped };
}

export function exportAll(m) {
	return ORDER.map((table) => ({ name: TABLES[table].file, data: "﻿" + exportTable(m, table) }));
}

export { Bad as CsvError };
