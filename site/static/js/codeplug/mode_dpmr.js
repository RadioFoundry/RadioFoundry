// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dPMR mode module of the Codeplug Editor (docs/spec/dpmr-codeplug.md): kind 7 on the channel-mode layer
// (channelmodes.js). Bytes to fields and back, and the fields the pages show, as data. dPMR names stations by a
// Common ID or by 24-bit addresses of its own, typed as dialed numbers: no contacts.

import { u8, u24, put24, grow } from "./modebytes.js";

export const CC_MAX = 63, CID_ALL = 255, FLAG_CSF = 0x01, FLAG_CC = 0x02, FLAG_OPEN = 0x04;
export const ID_ALL_FIRST = 0xF8339C, ID_ALL = 0xF833A6;
const WEIGHTS = [1464100, 146410, 14641, 1331, 121, 11, 1];

// A dialed number's address (3): seven characters, the last four also "*" (a talkgroup); "n******" every station of
// prefix n, "*******" every station. Null: not a dialed number
export function dialToId(s) {
	if (!/^[0-9*]{7}$/.test(s)) return null;
	const stars = s.split("*").length - 1;
	if (stars === 7) return ID_ALL;
	if (stars === 6 && s[0] !== "*") return ID_ALL_FIRST + Number(s[0]);
	if (/\*/.test(s.slice(0, 3))) return null;
	const v = [...s].reduce((a, c, i) => a + (c === "*" ? 10 : Number(c)) * WEIGHTS[i], 0);
	return v === 0 ? null : v;
}

// The dialed number of an address, null where none has it
export function idToDial(id) {
	if (id >= ID_ALL_FIRST && id <= ID_ALL) return (id === ID_ALL ? "*" : String(id - ID_ALL_FIRST)) + "******";
	if (id <= 0) return null;
	let v = id, s = "";
	for (let i = 0; i < 7; i++) {
		const k = Math.floor(v / WEIGHTS[i]);
		if (k > (i < 3 ? 9 : 10)) return null;
		s += k === 10 ? "*" : String(k);
		v -= k * WEIGHTS[i];
	}
	return s;
}

// An address as the editor shows it: "" for none, the dialed number, else hex ("0x123456"); and back (null: neither)
export const idText = (id) => (id ? idToDial(id) ?? "0x" + id.toString(16).toUpperCase().padStart(6, "0") : "");
export function textId(s) {
	const x = String(s ?? "").trim();
	if (x === "") return 0;
	if (/^0x[0-9a-f]{1,6}$/i.test(x)) return parseInt(x.slice(2), 16);
	return dialToId(x);
}

// --- Channel (2) ---

export function decodeChan(b) {
	const flags = u8(b, 0), cc = u8(b, 1);
	return {
		csf: (flags & FLAG_CSF) !== 0,
		cc: (flags & FLAG_CC) !== 0 && cc <= CC_MAX ? cc : null,
		open: (flags & FLAG_OPEN) !== 0,
		cid: u8(b, 2) || 1,
		called: idText(u24(b, 3)),
		own: idText(u24(b, 6)),
	};
}

export function encodeChan(p, prev = null) {
	const v = grow(prev, 9);
	const cc = Number.isInteger(p.cc) && p.cc >= 0 && p.cc <= CC_MAX ? p.cc : null;
	v[0] = (p.csf ? FLAG_CSF : 0) | (cc != null ? FLAG_CC : 0) | (p.open ? FLAG_OPEN : 0);
	v[1] = cc ?? 0;
	v[2] = p.cid >= 1 && p.cid <= CID_ALL ? p.cid : 1;
	put24(v, 3, textId(p.called) ?? 0);
	put24(v, 6, textId(p.own) ?? 0);
	return v;
}

// --- The radio-wide record (1): the own ID, "" = the DMR ID's last seven digits as a dialed number ---

export const decodeRadio = (b) => ({ ownId: idText(u24(b, 0)) });

export function encodeRadio(s, prev = null) {
	const id = textId(s.ownId);
	if (!id) return null;
	const v = grow(prev, 3);
	put24(v, 0, id);
	return v;
}

// The own ID a radio with this DMR ID uses when the record leaves it unset
export const ownFallback = (dmrId) => dialToId(String((dmrId % 10000000) || 1).padStart(7, "0"));

// An own ID is one station: a number without "*"
const ownOk = (s) => textId(s) != null && !String(s ?? "").includes("*");

export const dpmrKind = {
	id: 7,
	feature: "DPMR_ADDR",
	systemType: null,
	contacts: false,
	ownFreqs: true,
	defaultTx: true,
	recordFields: [],
	flags: {},
	newParams: () => ({ csf: false, cc: null, open: false, cid: 1, called: "", own: "" }),
	decode: decodeChan,
	encode: encodeChan,
	fields: () => [
		{ key: "cc", label: "editor.dpmr.cc", type: "int", min: 0, max: CC_MAX, any: true, help: "editor.dpmr.cc_help" },
		{ key: "csf", label: "editor.dpmr.addressing", type: "select", options: () => [[false, "editor.dpmr.addr_cid"], [true, "editor.dpmr.addr_24"]], help: "editor.dpmr.addressing_help" },
		{ key: "cid", label: "editor.dpmr.cid", type: "int", min: 1, max: CID_ALL, blank: 1, show: (p) => !p.csf, help: "editor.dpmr.cid_help" },
		{ key: "called", label: "editor.dpmr.called", type: "text", show: (p) => !!p.csf, help: "editor.dpmr.called_help" },
		{ key: "own", label: "editor.dpmr.own", type: "text", show: (p) => !!p.csf, help: "editor.dpmr.own_help" },
		{ key: "open", label: "editor.dpmr.squelch", type: "select", options: () => [[false, "editor.dpmr.squelch_id"], [true, "editor.dpmr.squelch_cc"]] },
	],
	validate(c, p, problem) {
		if (textId(p?.called) == null) problem.err("called", "dpmr_number");
		if (!ownOk(p?.own)) problem.err("own", "dpmr_own");
	},
	settings: {
		key: "dpmr",
		decode: decodeRadio,
		encode: encodeRadio,
		fields: [{ key: "ownId", label: "editor.dpmr.own_radio", type: "text", help: "editor.dpmr.own_radio_help" }],
		validate(s, problem) {
			if (!ownOk(s?.ownId)) problem.err("ownId", "dpmr_own");
		},
	},
};
