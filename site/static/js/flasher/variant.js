// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A radio model's hardware variants (board.toml [hardware] variants, radios.json variants): which one a radio is, read
// from the version text its stock firmware reports (variant_pattern), and whether the image the page is about to write
// is the one it runs. Several variants may share one board's image; one that needs its own names another board, or
// build option values of this one. No DOM here, so the Node tests can use it.

// The printable run of text around the first match of the radio's variant_pattern ("909E.DBB.EARSAB.020"), or null
export function versionText(radio, text) {
	if (!text) return null;
	// a model without variants: the first printable run after the identify reply's "Read_<size>_" and its zero bytes
	if (!radio?.variant_pattern) {
		const m = /Read_\w+_\0+([ -~]{8,48})/.exec(text);
		return m ? m[1].trim() : null;
	}
	const m = new RegExp(radio.variant_pattern).exec(text);
	if (!m) return null;
	const printable = (c) => c >= " " && c <= "~";
	let a = m.index, b = m.index + m[0].length;
	while (a > 0 && b - a < 48 && printable(text[a - 1])) a--;
	while (b < text.length && b - a < 48 && printable(text[b])) b++;
	return text.slice(a, b).trim();
}

// The variant code in a version text ("DBB"), or null
export function variantCode(radio, text) {
	if (!radio?.variant_pattern || !text) return null;
	const m = new RegExp(radio.variant_pattern).exec(text);
	return m ? m[1] : null;
}

// What a variant means for writing `boardId`'s image built with `options` ({name: value}; missing names are the
// defaults). kind:
//   ok           the variant runs this image and is supported
//   dev          the variant runs this image, its level below supported: write, with its notice shown
//   options      the variant runs this board with other build option values (need: {name: value})
//   other_board  the variant needs another board's image (board: its id)
//   unsupported  the variant is listed without an image, or the code is not listed at all (variant null)
export function verdict(radio, code, boardId, options = {}) {
	const v = (radio?.variants || []).find((x) => x.code === code) || null;
	if (!v || !v.runs || v.blocked) return { kind: "unsupported", variant: v, code };
	if (v.runs.board !== boardId) return { kind: "other_board", variant: v, code, board: v.runs.board };
	const defaults = Object.fromEntries((radio.flash?.build_options || []).map((o) => [o.name, o.values[0].id]));
	const need = Object.entries(v.runs.options || {}).filter(([n, val]) => (options[n] ?? defaults[n]) !== val);
	if (need.length) return { kind: "options", variant: v, code, need: Object.fromEntries(need) };
	return { kind: v.level === "supported" ? "ok" : "dev", variant: v, code };
}

// Whether a verdict lets the page write
export const writable = (vd) => vd.kind === "ok" || vd.kind === "dev";

// The variants a radio lists, for the page: the supported ones, those in development, the ones not supported
export function groups(radio) {
	const vs = radio?.variants || [];
	return {
		supported: vs.filter((v) => v.runs && !v.blocked && v.level === "supported"),
		dev: vs.filter((v) => v.runs && !v.blocked && v.level !== "supported"),
		none: vs.filter((v) => !v.runs || v.blocked),
	};
}

// The record the page works with once the hardware variant `code` of the radio card is known. A variant can run
// another board's image (board.toml variant_of: a board with no card of its own): its
// record is the card's with what differs per board (id, flash entry, switches) from the board's, listed on the card as
// variant_boards. The card itself for a variant that runs the card's board. null: a variant that runs no board, or a
// board the card doesn't list
export function recordFor(card, code) {
	const id = (card?.variants || []).find((v) => v.code === code)?.runs?.board;
	if (!id) return null;
	if (id === card.flash.board) return card;
	const vb = (card.variant_boards || []).find((x) => x.id === id);
	return vb ? { ...card, ...vb } : null;
}

// The radio card a running radio belongs to, by the name it reports on the debug link (VERSION board=), and the board
// that name is: the card's own, else one of its variant boards (board.toml variant_of, no card of their own). A variant
// board's names are never the card's debuglink_aliases, so the two images stay apart. {card, board}, or null
export function cardForName(radios, fbd, name) {
	const names = (id, vb = null) => fbd?.boards?.[id]?.debuglink_names || vb?.debuglink_names || [];
	for (const r of radios || []) if (names(r.flash.board).includes(name)) return { card: r, board: r.flash.board };
	for (const r of radios || []) for (const vb of r.variant_boards || []) if (names(vb.id, vb).includes(name)) return { card: r, board: vb.id };
	return null;
}

// The variant code of a card whose radio runs `board`: picked when it is one of them, else the first listed. null for a
// card without variants, or none that runs that board
export function variantForBoard(card, board, picked = null) {
	const codes = (card?.variants || []).filter((v) => v.runs?.board === board).map((v) => v.code);
	return codes.includes(picked) ? picked : codes[0] ?? null;
}
