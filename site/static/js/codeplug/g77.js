// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The CPS codeplug file .g77 (docs/spec/codeplug-g77.md): fills the editing model from one, with qdmr.js's note codes.
// Every position here is from that page. Its lists are as long as RadioFoundry's, so records keep their numbers.

import { bcd, getCoord, getFreq, getTone, u16 } from "./fields.js";
import { u32 } from "./modebytes.js";
import { LIMITS } from "./records.js";
import { followListen, listenBand, newChannel, newContact } from "./model.js";

export const G77_SIZE = 131072;

const GENERAL = { callsign: 224, dmrId: 232, boot1: 30016, boot2: 30032 };
const CHANNEL = 56, CONTACT = 24, DTMF = 32, APRS = 64, LIST = 80, ZONE = 176;
const APRS_AT = 5512, DTMF_AT = 12168, ZONE_MARKS = 32784, ZONES = 32816, CONTACTS = 95776, LIST_MARKS = 120352, LISTS = 120480;
// The marks of each 128 channels; their records start 16 bytes further on
const CHANNEL_MARKS = [14208, 45488, 52672, 59856, 67040, 74224, 81408, 88592];

const DIGITAL = 1, BAND_OF = { 2: "bcast", 3: "air" };	// channel modes; 0 is Analog
const DTMF_DIGITS = "0123456789ABCD*#";

// A file with a value the format doesn't have where the reader needs one. The message says where, never what
export class BadG77 extends Error {}

// Fills m from the file b and returns {counts, notes}, or throws BadG77. Checks exactly the values it imports: other
// bytes can differ in a good file
export function importG77(m, b) {
	const notes = new Map();
	const note = (code) => notes.set(code, (notes.get(code) || 0) + 1);
	let record = "file";
	const refuse = (field) => {
		throw new BadG77(`${record}: ${field}`);
	};
	const upTo = (max, v, field) => (v <= max ? v : refuse(field));
	const bit = (at, n) => (b[at + (n >> 3)] & (1 << (n & 7))) !== 0;
	const chars = (at, len) => {
		const raw = b.subarray(at, at + len), end = raw.findIndex((c) => c === 0x00 || c === 0xFF);
		return end < 0 ? raw : raw.subarray(0, end);
	};
	// latin1: whether bytes from 0xA0 on are known to be Latin-1; elsewhere only ASCII is sure
	const text = (at, len, latin1) => {
		let unknown = false;
		const s = Array.from(chars(at, len), (c) => {
			if ((c >= 0x20 && c < 0x7F) || (latin1 && c >= 0xA0)) return String.fromCharCode(c);
			unknown = true;
			return "?";
		}).join("");
		if (unknown) note("name_chars");
		return s;
	};
	const nameAt = (at) => text(at, 16, true) || refuse("name");
	const idAt = (at) => bcd(((b[at] << 24) | (b[at + 1] << 16) | (b[at + 2] << 8) | b[at + 3]) >>> 0, 8);
	const isDmrId = (id) => id >= 1 && id <= 0xFFFFFF;
	// The records that n numbers name; 0 is none, null stands for a record not in use or left out
	const refs = (at, n, of, max, field) => Array.from({ length: n }, (_, i) => upTo(max, u16(b, at + 2 * i), field))
		.filter((x) => x).map((x) => of.get(x) || null);

	if (b.length !== G77_SIZE) refuse("size");
	if (!CHANNEL_MARKS.some((at) => b.subarray(at, at + 16).some((x) => x))) refuse("channels");

	const contacts = new Map();
	for (let n = 1; n <= LIMITS.contacts; n++) {
		const at = CONTACTS + (n - 1) * CONTACT;
		if (b[at] === 0xFF) continue;
		record = `contact ${n}`;
		const name = nameAt(at), type = ["group", "private", "all"][b[at + 20] & 3] || refuse("type");
		const id = type === "all" ? 0xFFFFFF : idAt(at + 16) ?? refuse("ID"), timeslot = [1, 0, 2][b[at + 23] & 3] ?? refuse("timeslot");
		if (isDmrId(id)) contacts.set(n, newContact({ number: n, name, id, type, timeslot }));
		else note("contact_id");
	}

	const rxLists = new Map();
	for (let n = 1; n <= LIMITS.rxLists; n++) {
		const at = LISTS + (n - 1) * LIST, mark = b[LIST_MARKS + n - 1];
		if (!mark) continue;
		record = `TG list ${n}`;
		const members = refs(at + 16, LIMITS.rxListContacts, contacts, LIMITS.contacts, "contact");
		if (members.length !== mark - 1) refuse("number of contacts");
		rxLists.set(n, { number: n, name: nameAt(at), contacts: members.filter(Boolean) });
	}

	// A path entry as the editor takes it: capitals and digits, then the SSID
	const via = (at) => {
		const call = String.fromCharCode(...chars(at, 6)), upper = call.toUpperCase();
		if (!call) return "";
		const ok = /^[A-Za-z0-9]+$/.test(call);
		if (!ok || upper !== call) note("path_chars");
		if (!ok) return "";
		const ssid = upTo(15, b[at + 6], "path SSID");
		return ssid ? `${upper}-${ssid}` : upper;
	};
	const aprs = new Map();
	for (let n = 1; n <= LIMITS.aprs; n++) {
		const at = APRS_AT + (n - 1) * APRS, r = b.subarray(at, at + APRS);
		if (r[0] === 0xFF) continue;
		record = `APRS configuration ${n}`;
		const lat = getCoord(r[11], r[10], r[9]), lon = getCoord(r[14], r[13], r[12]), comment = text(at + 31, 24);
		if (Math.abs(lat) > 90 || Math.abs(lon) > 180 || [9, 12].some((o) => (u16(r, o) & 0x7FFF) > 9999)) refuse("position");
		if (comment.length > LIMITS.aprsComment) note("aprs_comment");
		// the steps of the CPS's position masking are not RadioFoundry's
		if (r[61] >> 5) note("aprs_masking");
		aprs.set(n, {
			number: n, name: text(at, LIMITS.aprsName) || refuse("name"), ssid: upTo(15, r[8], "SSID"), lat, lon, path1: via(at + 15), path2: via(at + 22),
			symTable: r[29] & 0x01 ? "\\" : "/", symCode: String.fromCharCode(0x21 + upTo(93, r[30], "icon")),
			comment: comment.slice(0, LIMITS.aprsComment), txHz: upTo(99999999, u32(r, 55), "TX frequency") * 10, baud300: (r[61] & 0x01) !== 0,
			useFixed: (r[61] & 0x02) !== 0, qsy: (r[61] & 0x04) !== 0, silent: (r[61] & 0x08) !== 0, ambiguity: 0,
		});
	}

	const channels = new Map();
	for (let n = 1; n <= LIMITS.channels; n++) {
		const marks = CHANNEL_MARKS[(n - 1) >> 7], k = (n - 1) & 127;
		if (!bit(marks, k)) continue;
		record = `channel ${n}`;
		const at = marks + 16 + k * CHANNEL, r = b.subarray(at, at + CHANNEL);
		const name = nameAt(at), mode = r[24] & 3, rxHz = getFreq(r, 16) || refuse("RX frequency"), band = listenBand(rxHz);
		// RadioFoundry chooses broadcast FM and AM by the frequency, so elsewhere these modes have no channel
		if (BAND_OF[mode] && band !== BAND_OF[mode]) {
			note("channel_type");
			continue;
		}
		const txHz = band ? rxHz : getFreq(r, 20);
		if (!txHz) {
			note("bad_frequency");
			continue;
		}
		const tone = (o) => {
			const x = getTone(r, o);
			if (!x && u16(r, o) !== 0xFFFF) note("bad_tone");
			return x;
		};
		const c = {
			number: n, name, rxHz, txHz,
			mode: mode === DIGITAL ? "dmr" : "fm", power: upTo(10, r[25] & 0x0F, "power"), tot: upTo(33, r[27], "TOT") * 15,
			rxOnly: (r[51] & 0x04) !== 0, allSkip: (r[51] & 0x10) !== 0, zoneSkip: (r[51] & 0x20) !== 0, vox: (r[51] & 0x40) !== 0,
			noBeep: (r[38] & 0x40) !== 0, noEco: (r[38] & 0x20) !== 0, useLocation: (r[38] & 0x08) !== 0,
			lat: getCoord(r[29], r[28], r[26]), lon: getCoord(r[36], r[31], r[30]), aprs: aprs.get(upTo(LIMITS.aprs, r[45], "APRS")) ?? null,
		};
		// the CPS fills these in for one kind of channel only: the other kind's bytes mean nothing
		if (mode === DIGITAL) {
			const [contact] = refs(at + 46, 1, contacts, LIMITS.contacts, "contact");
			// the radio then calls the first talkgroup of the TG list (dmr-voice.md 2)
			if (contact === null) note("channel_contact");
			const ownId = r[38] & 0x80 ? (r[39] << 16) | (r[40] << 8) | r[41] : null;
			if (ownId === 0) note("radio_id_type");
			Object.assign(c, {
				colorCode: upTo(15, r[44], "color code"), timeslot: r[49] & 0x40 ? 2 : 1,
				contact: contact ?? null, rxList: rxLists.get(upTo(LIMITS.rxLists, r[43], "TG list")) ?? null,
				dmrId: ownId ?? 0, dmo: (r[38] & 0x04) !== 0,
				aliasTs1: r[48] & 3, aliasTs2: (r[48] >> 2) & 3,
			});
		} else {
			Object.assign(c, {
				colorCode: 0, bw: r[51] & 0x02 ? 25 : 12.5, squelch: upTo(21, r[55] & 0x1F, "squelch"),
				rxTone: tone(32), txTone: tone(34),
			});
		}
		if (!c.tot) note("tot_off");
		channels.set(n, followListen(newChannel(c)));
	}

	const zones = [];
	for (let n = 1; n <= LIMITS.zones; n++) {
		if (!bit(ZONE_MARKS, n - 1)) continue;
		record = `zone ${n}`;
		const at = ZONES + (n - 1) * ZONE;
		zones.push({ name: nameAt(at), channels: refs(at + 16, LIMITS.zoneChannels, channels, LIMITS.channels, "channel").filter(Boolean), slot: null });
	}

	const dtmfContacts = [];
	for (let n = 1; n <= LIMITS.dtmfContacts; n++) {
		const at = DTMF_AT + (n - 1) * DTMF;
		if (b[at] === 0xFF) continue;
		record = `DTMF contact ${n}`;
		const raw = b.subarray(at + 16, at + DTMF), end = raw.indexOf(0xFF);
		const name = nameAt(at), code = Array.from(end < 0 ? raw : raw.subarray(0, end), (d) => DTMF_DIGITS[d] ?? refuse("code")).join("");
		if (code) dtmfContacts.push({ number: n, name, code });
	}

	const dmrId = idAt(GENERAL.dmrId);
	if (!isDmrId(dmrId)) note("radio_id_type");
	Object.assign(m.general, {
		radioName: text(GENERAL.callsign, LIMITS.radioName), dmrId: isDmrId(dmrId) ? dmrId : 0,
		bootLine1: text(GENERAL.boot1, LIMITS.bootText), bootLine2: text(GENERAL.boot2, LIMITS.bootText),
	});
	Object.assign(m, {
		channels: [...channels.values()], contacts: [...contacts.values()], rxLists: [...rxLists.values()], aprs: [...aprs.values()],
		zones, dtmfContacts,
	});
	const counts = { channels: channels.size, contacts: contacts.size, rxLists: rxLists.size, zones: zones.length };
	return { counts, notes: [...notes].map(([code, n]) => ({ code, n })) };
}
