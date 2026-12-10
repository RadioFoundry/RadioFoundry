// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A radio model's hardware variants (variant.js): the code read from a stock version text, and what it means for the
// image about to be written. A synthetic radio covers every kind of verdict; the real board data must satisfy the same
// rules tools/boards.py checks.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { versionText, variantCode, verdict, writable, groups, recordFor, cardForName, variantForBoard } from "../static/js/flasher/variant.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const radios = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8")).radios;
const fbd = JSON.parse(readFileSync(join(DIR, "flash-boards.json"), "utf8"));

// One model, four kinds of hardware: A and B share the default image, C needs a build option of it, D another board's
// image, E nothing yet; B is in development
const radio = {
	flash: { board: "m1", build_options: [{ name: "rf", values: [{ id: "one" }, { id: "two" }] }] },
	variant_pattern: "V1\\.([A-Z])\\.X",
	variants: [
		{ code: "A", name: "first", level: "supported", runs: { board: "m1" } },
		{ code: "B", name: "second", level: "testing", notice: "careful", runs: { board: "m1" } },
		{ code: "C", name: "third", level: "supported", runs: { board: "m1", options: { rf: "two" } } },
		{ code: "D", name: "fourth", level: "supported", runs: { board: "m2" } },
		{ code: "E", name: "fifth" },
	],
};

test("the code and the version text come from the radio's pattern", () => {
	const reply = "  Read_2M_\0\0\x03\0V1.B.X.017\0Jan 1\0+MODEL+";
	assert.equal(variantCode(radio, reply), "B");
	assert.equal(versionText(radio, reply), "V1.B.X.017");
	assert.equal(variantCode(radio, "V1.b.X"), null);
	assert.equal(variantCode({}, "V1.A.X"), null, "a radio without variants has no code");
	assert.equal(versionText(radio, null), null);
	// a model without variants still has its version text: the identify alone must not read as no answer
	const plain = "  Read_2M_\0\0B49E.DBT.EOPSAB.021.Jan 19 2025\0\0\x0015:43:08\0\0+MODEL+";
	assert.equal(versionText({}, plain), "B49E.DBT.EOPSAB.021.Jan 19 2025");
	assert.equal(versionText({}, "  Read_2M_\0\0\x03\0"), null);
	// a long printable run is cut, not taken whole
	assert.ok(versionText(radio, `${"x".repeat(200)}V1.A.X${"y".repeat(200)}`).length <= 48);
});

test("a verdict for every kind of variant", () => {
	const kind = (code, board = "m1", opts = {}) => verdict(radio, code, board, opts).kind;
	assert.equal(kind("A"), "ok");
	assert.equal(kind("B"), "dev");
	assert.equal(verdict(radio, "B", "m1").variant.notice, "careful");
	// a variant that needs a build option: the default value is not it, the chosen one is
	assert.equal(kind("C"), "options");
	assert.deepEqual(verdict(radio, "C", "m1").need, { rf: "two" });
	assert.equal(kind("C", "m1", { rf: "two" }), "ok");
	assert.equal(kind("A", "m1", { rf: "two" }), "ok", "an option the variant does not name does not matter");
	assert.equal(kind("D"), "other_board");
	assert.equal(verdict(radio, "D", "m1").board, "m2");
	assert.equal(kind("D", "m2"), "ok");
	assert.equal(kind("E"), "unsupported");
	assert.equal(kind("Z"), "unsupported");
	assert.equal(verdict(radio, "Z", "m1").variant, null);
	assert.deepEqual(["A", "B", "C", "D", "E"].map((c) => writable(verdict(radio, c, "m1"))), [true, true, false, false, false]);
});

test("the variants grouped for the page", () => {
	const g = groups(radio);
	assert.deepEqual(g.supported.map((v) => v.code), ["A", "C", "D"]);
	assert.deepEqual(g.dev.map((v) => v.code), ["B"]);
	assert.deepEqual(g.none.map((v) => v.code), ["E"]);
	assert.deepEqual(groups({}), { supported: [], dev: [], none: [] });
});

test("every radio that lists variants: a supported one runs its image, and the in-development ones say why", () => {
	const listed = radios.filter((r) => r.variants?.length);
	assert.ok(listed.length > 0);
	for (const r of listed) {
		assert.ok(r.variant_pattern && r.variant_check, r.id);
		const ok = r.variants.filter((v) => verdict(r, v.code, r.flash.board).kind === "ok");
		assert.ok(r.status !== "supported" || ok.length > 0, `${r.id}: a supported radio needs a supported variant`);
		for (const v of r.variants) {
			if (v.runs && v.level !== "supported") assert.ok(v.notice, `${r.id} ${v.code}`);
			// the pattern finds each code in a version text shaped like the check text's example
			assert.equal(new RegExp(r.variant_pattern).test(r.variant_check), true, `${r.id}: the check text shows a version`);
		}
	}
});

test("recordFor: a variant that runs another board's image gets that board's record, the card's own variant the card", () => {
	const card = { id: "m", name: "M", flash: { board: "m1", family: "f1" }, unsupported: ["X"], config: { full: ["A"] },
		variants: [{ code: "A", runs: { board: "m1" } }, { code: "B", runs: { board: "m2" } }, { code: "C", runs: { board: "m3" } }, { code: "D" }],
		variant_boards: [{ id: "m2", flash: { board: "m2", family: "f2" }, unsupported: ["Y"], config: { full: ["A", "B"] } }] };
	assert.equal(recordFor(card, "A"), card);
	const b = recordFor(card, "B");
	assert.deepEqual([b.id, b.flash.board, b.flash.family, b.unsupported, b.config.full], ["m2", "m2", "f2", ["Y"], ["A", "B"]]);
	assert.equal(b.name, "M", "what the boards share stays the card's");
	assert.equal(recordFor(card, "C"), null, "a board the card doesn't list");
	assert.equal(recordFor(card, "D"), null, "a variant with no image");
	assert.equal(recordFor(card, "Z"), null, "no such variant");
	assert.equal(recordFor(null, "A"), null);
});

test("a card with variant boards reaches each: the variant that runs it has a record, and the card's own variant the card", () => {
	const card = radios.find((r) => r.variant_boards?.length);
	assert.ok(card, "a card with variant_boards");
	for (const vb of card.variant_boards) {
		const v = card.variants.find((x) => x.runs?.board === vb.id);
		assert.ok(v, `${vb.id}: a variant runs it`);
		const rec = recordFor(card, v.code);
		assert.equal(rec.flash.board, vb.id);
		assert.equal(rec.id, vb.id, "the build asks for the board's id");
		assert.ok(rec.config.full.length > 0 && Array.isArray(rec.unsupported) && Array.isArray(rec.not_written), `${vb.id}: switches`);
		// the page's verdict for that variant on that record is not another board's image
		assert.notEqual(verdict(rec, v.code, rec.flash.board).kind, "other_board");
		assert.equal(verdict(card, v.code, card.flash.board).kind, "other_board", "on the card alone that variant is another board's image");
	}
	const own = card.variants.find((x) => x.runs?.board === card.flash.board);
	assert.equal(recordFor(card, own.code), card);
	assert.equal(radios.some((r) => card.variant_boards.some((vb) => vb.id === r.id)), false, "a variant board has no card of its own");
});

test("a running radio's reported name finds its card, also when the name is a variant board's (Update, Detect Radio)", () => {
	const card = radios.find((r) => r.variant_boards?.length);
	assert.ok(card, "a card with variant_boards");
	for (const name of fbd.boards[card.flash.board].debuglink_names) {
		assert.deepEqual(cardForName(radios, fbd, name), { card, board: card.flash.board });
		const code = variantForBoard(card, card.flash.board);
		assert.equal(recordFor(card, code), card);
	}
	for (const vb of card.variant_boards) {
		const names = fbd.boards[vb.id].debuglink_names;
		assert.ok(names.length);
		// a variant board's names stay out of the card's own (debuglink_aliases), so the two images stay apart
		for (const n of names) assert.ok(!fbd.boards[card.flash.board].debuglink_names.includes(n), n);
		for (const name of names) {
			const found = cardForName(radios, fbd, name);
			assert.deepEqual(found, { card, board: vb.id }, name);
			const code = variantForBoard(card, found.board);
			assert.equal(recordFor(card, code).id, vb.id, "the variant's record, with its own id for releases and builds");
		}
	}
	assert.equal(cardForName(radios, fbd, "NO-SUCH-RADIO"), null);
	// the pick stays when it runs that board; a pick of another board's variant is replaced
	const synth = { flash: { board: "m1" }, variants: [{ code: "A", runs: { board: "m1" } }, { code: "B", runs: { board: "m1" } }, { code: "C", runs: { board: "m2" } }] };
	assert.equal(variantForBoard(synth, "m1", "B"), "B");
	assert.equal(variantForBoard(synth, "m1", "C"), "A");
	assert.equal(variantForBoard(synth, "m2"), "C");
	assert.equal(variantForBoard({ flash: { board: "x" } }, "x"), null);
});
