// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The parts of a codeplug image that hold nothing of the codeplug: what the layout has no field for
// (docs/spec/open-firmware-cps.md 7.2-7.5), the record slots not in use, and what follows the end of a list or a code.
// Another firmware's data, keys among it, can be left there: RadioFoundry writes only the records it uses. Also the
// passwords only another firmware uses.

import { EE, FL, SETTINGS_AREA } from "./image.js";
import {
	LIMITS, CH_SIZE, bankBitmap, channelAddr, decodeChannel, GENERAL, GENERAL_SIZE, LUCZ, VFO, BOOT_TEXT, zoneLayout, ZONE_BITMAP,
	ZONE_DATA, ZONE_RECORD, CONTACTS, CONTACT_SIZE, decodeContact, M17_CONTACT, LIST_COUNTS, LISTS, LIST_SIZE, DTMF_CONTACTS, decodeDtmf,
	APRS_BASE, APRS_SIZE, decodeAprs,
} from "./records.js";
import { AREA1, AREA1_SIZE, AREA2, HEADER, readHeader, unreadable } from "./iddb.js";

const tagged = (b, at, tag) => tag.every((c, i) => b[at + i] === c);

const PIN_ON = EE + 0x7519, PIN = EE + 0x751C;

const FIELDS = [
	[EE + 0x0080, GENERAL + GENERAL_SIZE],	// device info, general settings
	[EE + 0x1400, EE + 0x1478],	// DTMF settings
	[APRS_BASE, APRS_BASE + LIMITS.aprs * APRS_SIZE],
	[DTMF_CONTACTS, DTMF_CONTACTS + LIMITS.dtmfContacts * 32],
	[bankBitmap(0), channelAddr(128) + CH_SIZE],
	[EE + 0x7518, EE + 0x751A],	// boot screen, boot PIN on
	[PIN, PIN + 3],
	[EE + 0x7524, EE + 0x7538],	// quick keys
	[BOOT_TEXT, BOOT_TEXT + 32],
	[VFO[0], VFO[1] + CH_SIZE],
	[ZONE_BITMAP, ZONE_DATA + LIMITS.zones * ZONE_RECORD],
	SETTINGS_AREA,
	[bankBitmap(1), LIST_COUNTS + LIMITS.rxLists],	// channels 129-1024, contacts, the lists' counts
	[LISTS, LISTS + LIMITS.rxLists * LIST_SIZE],
];

// The last used channels (7.3.10), with their tag only: another firmware's settings block starts right after (7.7)
const lastUsed = (b) => (tagged(b, LUCZ, [0x4C, 0x55, 0x43, 0x5A]) ? [[LUCZ, LUCZ + 4 + 70]] : []);

// Custom data (7.4): a tag, a version, then blocks of type, length and data, types 1 to 5. Another type's data goes, its
// header stays for the walk
const CUSTOM = FL, CUSTOM_MAX = 0x10000, CUSTOM_TYPES = 5, CUSTOM_TAG = [0x4F, 0x70, 0x65, 0x6E, 0x47, 0x44, 0x37, 0x37];
function customData(b) {
	if (!tagged(b, CUSTOM, CUSTOM_TAG)) return [];
	const v = new DataView(b.buffer, b.byteOffset + CUSTOM, CUSTOM_MAX);
	const out = [];
	let at = 12, from = CUSTOM;
	while (at + 8 <= CUSTOM_MAX) {
		const type = v.getUint32(at, true), len = v.getUint32(at + 4, true);
		if (type === 0xFFFFFFFF || !len || len > CUSTOM_MAX - at - 8) break;
		if (type < 1 || type > CUSTOM_TYPES) {
			out.push([from, CUSTOM + at + 8]);
			from = CUSTOM + at + 8 + len;
		}
		at += 8 + len;
	}
	return [...out, [from, CUSTOM + at]];
}

// The DMR ID database (7.5): the header and its records. Format n has its second area where the voice prompts are. A
// header the editor can't read leaves both areas as they are; one that counts more than the largest codeplug space
// holds is no database, as on the radio
const SPACE_END = 0x2120000;
function database(b) {
	if (unreadable(b)) return [[AREA1, AREA1 + AREA1_SIZE], [AREA2, b.length]];
	const h = readHeader(b);
	if (!h) return [];
	let first = Math.min(h.size, AREA1_SIZE), rest = h.size - first;
	if (h.format !== "C") {
		const n = Math.min(h.count, Math.floor((AREA1_SIZE - HEADER) / h.rec));
		first = HEADER + n * h.rec;
		rest = (h.count - n) * h.rec;
	}
	const second = h.format === "n" ? FL + 0x8F400 : AREA2;
	return second + rest > SPACE_END ? [] : [[AREA1, AREA1 + first], [second, second + rest]];
}

// Zeros after the last of max 16-bit numbers, which the first 0 or one above top ends
function endNumbers(r, max, top) {
	const number = (n) => r[16 + 2 * n] | (r[17 + 2 * n] << 8);
	let n = 0;
	while (n < max && number(n) && number(n) <= top) n++;
	r.fill(0, 16 + 2 * n);
}

// A mode's contact the page can't read (m17-codeplug.md 5) is the radio's, so never erased: an M17 one whatever its
// address, or another kind (1-0x7E) whose last byte is as a contact record has it. Anything else in a free slot is
// another firmware's leftovers, a key perhaps
function kindContact(r) {
	const kind = r[0x14] & 0x7F;
	return r[0] !== 0xFF && (r[0x14] & 0x80) !== 0 && kind !== 0 && kind !== 0x7F && (r[0x14] === M17_CONTACT || (r[0x17] & 0xFE) === 0);
}

function clearSlots(b) {
	const slots = (n, base, size, used, blank = 0xFF) => {
		for (let i = 0; i < n; i++) {
			const r = b.subarray(base + i * size, base + (i + 1) * size);
			if (!used(r, i)) r.fill(blank);
		}
	};
	for (let bank = 0; bank < LIMITS.channels / 128; bank++) {
		const bits = bankBitmap(bank);
		slots(128, bits + 16, CH_SIZE, (r, i) => b[bits + (i >> 3)] & (1 << (i & 7)) && decodeChannel(r));
	}
	// an unused zone as an empty codeplug has it, so the table still reads as its layout
	const per = zoneLayout(b), size = 16 + 2 * per;
	slots(LIMITS.zones, ZONE_DATA, size, (r, i) => {
		const bit = 1 << (i & 7), used = b[ZONE_BITMAP + (i >> 3)] & bit && r[0] !== 0 && r[0] !== 0xFF;
		if (used) endNumbers(r, per, 0xFFFF);
		else b[ZONE_BITMAP + (i >> 3)] &= ~bit;	// one marked without a zone too: a blank record there would count as bad
		return used;
	}, per === 80 ? 0 : 0xFF);
	b.fill(0xFF, ZONE_DATA + LIMITS.zones * size, ZONE_DATA + LIMITS.zones * ZONE_RECORD);
	b[ZONE_BITMAP + (LIMITS.zones >> 3)] &= (1 << (LIMITS.zones & 7)) - 1;
	b.fill(0, ZONE_BITMAP + (LIMITS.zones >> 3) + 1, ZONE_DATA);
	slots(LIMITS.contacts, CONTACTS, CONTACT_SIZE, (r) => decodeContact(r) || kindContact(r));
	slots(LIMITS.rxLists, LISTS, LIST_SIZE, (r, i) => {
		const count = b[LIST_COUNTS + i];
		if (count === 0 || count === 0xFF) return false;
		endNumbers(r, Math.min(count - 1, 32), LIMITS.contacts);
		return true;
	});
	slots(LIMITS.dtmfContacts, DTMF_CONTACTS, 32, (r) => {
		const d = decodeDtmf(r);
		if (d) r.fill(0xFF, 16 + d.code.length);
		return d;
	});
	slots(LIMITS.aprs, APRS_BASE, APRS_SIZE, decodeAprs);
	slots(2, VFO[0], CH_SIZE, decodeChannel);
}

// Passwords only another firmware uses, which the editor doesn't show: the programming password (7.3.2), the DTMF kill
// and wake codes (7.3.9) and the boot PIN (7.2), turned off too, or that firmware would ask for an empty one
function clearPasswords(b) {
	b.fill(0xFF, GENERAL + 0x20, GENERAL + GENERAL_SIZE);
	b.fill(0xFF, EE + 0x1408, EE + 0x1428);
	const pin = b.subarray(PIN, PIN + 3);
	if (pin.every((x) => x === 0xFF)) return;
	pin.fill(0xFF);
	b[PIN_ON] &= ~1;
}

// All of it erased, in place: for a file that leaves this browser
export function clearUnused(b) {
	let at = 0;
	for (const [from, to] of [...FIELDS, ...lastUsed(b), ...customData(b), ...database(b)].sort((x, y) => x[0] - y[0])) {
		if (from > at) b.fill(0xFF, at, from);
		at = Math.max(at, to);
	}
	b.fill(0xFF, at);
	clearSlots(b);
	clearPasswords(b);
}
