// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Field encodings of the open-firmware codeplug (docs/spec/open-firmware-cps.md 7.3): BCD frequencies, DMR IDs and
// tones, 0xFF-padded names, 24-bit locations. The C reference is core/codeplug/codeplug.c. Runs in browsers and Node.

// Packed BCD, most significant digit first in the word; null if a nibble is not 0-9
export function bcd(word, digits) {
	let v = 0;
	for (let i = digits - 1; i >= 0; i--) {
		const d = Math.floor(word / 16 ** i) % 16;
		if (d > 9) return null;
		v = v * 10 + d;
	}
	return v;
}

export function toBcd(v, digits) {
	let w = 0;
	for (let i = 0; i < digits; i++) {
		w += (v % 10) * 16 ** i;
		v = Math.floor(v / 10);
	}
	return w;
}

// Frequency: BCD of 10 Hz units as a LE word (438.500 MHz = bytes 00 00 85 43); null if malformed or 0
export function getFreq(b, off) {
	const w = (b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (b[off + 3] << 24)) >>> 0;
	const v = bcd(w, 8);
	return v ? v * 10 : null;
}

// Whether a record has room for a frequency: eight digits of 10 Hz units, so below 1 GHz. putFreq drops a ninth digit
export const freqFits = (hz) => hz > 0 && hz < 1e9;

export function putFreq(b, off, hz) {
	const w = toBcd(Math.round(hz / 10), 8);
	b[off] = w & 0xFF;
	b[off + 1] = (w >>> 8) & 0xFF;
	b[off + 2] = (w >>> 16) & 0xFF;
	b[off + 3] = (w >>> 24) & 0xFF;
}

// DMR ID or talkgroup: 8 BCD digits, bytes in reading order; 0 if malformed or above 24 bits
export function getBcdId(b, off) {
	const w = ((b[off] << 24) | (b[off + 1] << 16) | (b[off + 2] << 8) | b[off + 3]) >>> 0;
	const v = bcd(w, 8);
	return v === null || v > 0xFFFFFF ? 0 : v;
}

export function putBcdId(b, off, id) {
	const w = toBcd(id, 8);
	b[off] = (w >>> 24) & 0xFF;
	b[off + 1] = (w >>> 16) & 0xFF;
	b[off + 2] = (w >>> 8) & 0xFF;
	b[off + 3] = w & 0xFF;
}

// The 50 standard CTCSS tones (Hz) and the 104 standard DCS codes (octal, as written), in order
export const CTCSS = [67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5, 107.2, 110.9,
	114.8, 118.8, 123.0, 127.3, 131.8, 136.5, 141.3, 146.2, 151.4, 156.7, 159.8, 162.2, 165.5, 167.9, 171.3, 173.8, 177.3,
	179.9, 183.5, 186.2, 189.9, 192.8, 196.6, 199.5, 203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1];
export const DCS = [23, 25, 26, 31, 32, 36, 43, 47, 51, 53, 54, 65, 71, 72, 73, 74, 114, 115, 116, 122, 125, 131, 132, 134,
	143, 145, 152, 155, 156, 162, 165, 172, 174, 205, 212, 223, 225, 226, 243, 244, 245, 246, 251, 252, 255, 261, 263, 265,
	266, 271, 274, 306, 311, 315, 325, 331, 332, 343, 346, 351, 356, 364, 365, 371, 411, 412, 413, 423, 431, 432, 445, 446,
	452, 454, 455, 462, 464, 465, 466, 503, 506, 516, 523, 526, 532, 546, 565, 606, 612, 624, 627, 631, 632, 654, 662, 664,
	703, 712, 723, 731, 732, 734, 743, 754];
// Every standard tone as parseTone writes it: the CTCSS tones, then each DCS code normal and inverted
export const TONES = [...CTCSS.map((f) => f.toFixed(1)), ...DCS.flatMap((d) => ["N", "I"].map((p) => `D${String(d).padStart(3, "0")}${p}`))];

// Tone as text: "" none, "88.5" CTCSS, "D023N" / "D023I" DCS normal / inverted. Malformed words read as none
export function getTone(b, off) {
	const v = b[off] | (b[off + 1] << 8);
	if (v === 0 || v === 0xFFFF) return "";
	if (v & 0x8000) {
		let code = "";
		for (let i = 2; i >= 0; i--) {
			const d = (v >> (4 * i)) & 0xF;
			if (d > 7) return "";
			code += d;
		}
		return "D" + code + (v & 0x4000 ? "I" : "N");
	}
	if (v & 0x4000) return "";
	const tenths = bcd(v, 4);
	if (tenths === null || tenths < 300 || tenths > 3000) return "";
	return (tenths / 10).toFixed(1);
}

// Normalized tone text, or null if it can't be a tone: accepts "", "none", "88.5", "D23", "D023", "D023N", "D023I"
export function parseTone(text) {
	const s = String(text ?? "").trim().toUpperCase();
	if (s === "" || s === "NONE" || s === "OFF") return "";
	let m = /^D?([0-7]{1,3})([NI])$/.exec(s) || /^D([0-7]{1,3})$/.exec(s);
	if (m) return "D" + m[1].padStart(3, "0") + (m[2] || "N");
	m = /^(\d{2,3})(?:\.(\d))?$/.exec(s);
	if (m) {
		const tenths = Number(m[1]) * 10 + Number(m[2] || 0);
		if (tenths >= 300 && tenths <= 3000) return (tenths / 10).toFixed(1);
	}
	return null;
}

export function putTone(b, off, text) {
	const t = parseTone(text) ?? "";
	let w = 0xFFFF;
	if (t.startsWith("D")) {
		w = 0x8000 | (t.endsWith("I") ? 0x4000 : 0) | (Number(t[1]) << 8) | (Number(t[2]) << 4) | Number(t[3]);
	} else if (t) {
		w = toBcd(Math.round(Number(t) * 10), 4);
	}
	b[off] = w & 0xFF;
	b[off + 1] = w >> 8;
}

// font.h's extra glyphs (tools/i18n.py MACROS): a character with no Latin-1 byte, then the byte the radio draws it as.
// "·" (B7) and "°" (B0) keep their Latin-1 bytes; putName checks Latin-1 first, so it does not rewrite them
const TEXT_TO_BYTE = { "\u2026": 0x80, "\u2192": 0x82, "\u2912": 0x84, "\u2913": 0x85 };
const BYTE_TO_TEXT = Object.fromEntries(Object.entries(TEXT_TO_BYTE).map(([t, b]) => [b, t]));

// A name field holds the text the radio draws: ASCII and Latin-1 (U+00A0-U+00FF) one byte each, font.h's glyphs their
// byte, and other characters (Chinese) UTF-8, three bytes a character. The radio's text layer reads a three-byte
// sequence as one character and anything else as one byte (docs/dev/translating.md), so this mirrors it.
export function getName(b, off, len) {
	let s = "";
	for (let i = 0; i < len; ) {
		const c = b[off + i];
		if (c === 0x00 || c === 0xFF) break;
		if (BYTE_TO_TEXT[c] !== undefined) {
			s += BYTE_TO_TEXT[c];
			i += 1;
			continue;
		}
		if ((c & 0xF0) === 0xE0 && i + 2 < len) {
			const c1 = b[off + i + 1], c2 = b[off + i + 2];
			if ((c1 & 0xC0) === 0x80 && (c2 & 0xC0) === 0x80) {
				const cp = ((c & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
				if (cp >= 0x800) { s += String.fromCodePoint(cp); i += 3; continue; }
			}
		}
		s += String.fromCharCode(c);
		i += 1;
	}
	return s;
}

// A character's bytes in a name field, null for one the radio can't draw (control, two-byte, above the BMP)
function charBytes(ch) {
	if (TEXT_TO_BYTE[ch] !== undefined) return [TEXT_TO_BYTE[ch]];
	const cp = ch.codePointAt(0);
	if (cp === 0x81 || cp === 0x83) return [cp];	// font glyph bytes (middle dot, degree): keep as-is
	if ((cp >= 0x20 && cp < 0x7F) || (cp >= 0xA0 && cp < 0xFF)) return [cp];
	if (cp >= 0x800 && cp <= 0xFFFF) return [0xE0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3F), 0x80 | (cp & 0x3F)];
	return null;
}

// Whether a name field holds every character of the text
export const canStore = (text) => [...text].every((ch) => charBytes(ch) !== null);

// The bytes a name field takes, by putName's rules: a character the radio draws is one byte, Chinese is three
export function nameBytes(text) {
	let n = 0;
	for (const ch of String(text ?? "")) n += charBytes(ch)?.length ?? 1;
	return n;
}

// The start of the text that putName has room for: the text itself when all of it fits
export function fitName(text, max) {
	let n = 0, out = "";
	for (const ch of text) {
		n += nameBytes(ch);
		if (n > max) return out;
		out += ch;
	}
	return text;
}

// The text, then 0xFF padding, a character never cut in half: a character the radio can't draw becomes '?'
export function putName(b, off, len, text) {
	b.fill(0xFF, off, off + len);
	const s = String(text ?? "");
	let i = 0;
	for (const ch of s) {
		const bytes = charBytes(ch) ?? [0x3F];
		if (i + bytes.length > len) break;
		for (const by of bytes) b[off + i++] = by;
	}
}

// 24-bit coordinate (7.3.3): bit 23 sign (south / west), bits 22-15 whole degrees, bits 14-0 1/10000 degree
export function getCoord(hi, mid, lo) {
	const v = (hi << 16) | (mid << 8) | lo;
	const deg = (v >> 15) & 0xFF;
	const frac = Math.min(v & 0x7FFF, 9999);
	const x = deg + frac / 10000;
	return v & 0x800000 ? -x : x;
}

export function coordBytes(x) {
	const a = Math.min(Math.abs(Number(x) || 0), 255.9999);
	let deg = Math.floor(a);
	let frac = Math.round((a - deg) * 10000);
	if (frac > 9999) {
		deg++;
		frac = 0;
	}
	const v = (x < 0 ? 0x800000 : 0) | (deg << 15) | frac;
	return [(v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF];
}

// Letters without a decomposed form, spelled in plain Latin (the rest lose their accents through NFD)
const FOLD = { Ł: "L", ł: "l", Đ: "D", đ: "d", Ħ: "H", ħ: "h", ı: "i", Œ: "OE", œ: "oe", Æ: "AE", æ: "ae", Ø: "O", ø: "o", ß: "ss", Þ: "Th", þ: "th", Ð: "D", ð: "d" };
export const foldLetters = (s) => String(s ?? "").replace(/[ŁłĐđĦħıŒœÆæØøßÞþÐð]/g, (c) => FOLD[c]);

export const u16 = (b, off) => b[off] | (b[off + 1] << 8);

export function put16(b, off, v) {
	b[off] = v & 0xFF;
	b[off + 1] = (v >> 8) & 0xFF;
}

export function mhz(hz) {
	return hz == null ? "" : (hz / 1e6).toFixed(5).replace(/0{1,2}$/, "");
}

// "446.00625" or "446006250" (Hz) to Hz on the 10 Hz grid; null if it isn't a frequency below 1 GHz
export function parseFreq(text) {
	const s = String(text ?? "").trim();
	if (!/^\d+(\.\d+)?$/.test(s)) return null;
	const n = Number(s);
	const hz = n < 1e4 ? Math.round(n * 1e5) * 10 : Math.round(n / 10) * 10;
	return freqFits(hz) ? hz : null;
}
