// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DOM's own append() and replaceChildren() print a null argument as "null" on the page (h() drops it): no call in
// the site's scripts may pass a conditional whose empty case is null or undefined. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

// The top-level text of each argument of the call that opens at src[i - 1]; strings and nested brackets are left out
function args(src, i) {
	const out = [""];
	for (let depth = 0; i < src.length; i++) {
		const c = src[i];
		if (c === '"' || c === "'" || c === "`") {
			while (++i < src.length && src[i] !== c) if (src[i] === "\\") i++;
			continue;
		}
		if (src.startsWith("//", i)) { i = src.indexOf("\n", i); continue; }
		if ("([{".includes(c)) depth++;
		else if (")]}".includes(c) && depth-- === 0) break;
		else if (c === "," && depth === 0) out.push("");
		else if (depth === 0) out[out.length - 1] += c;
	}
	return out.map((a) => a.trim());
}

function nullArgs(src) {
	const found = [];
	for (const m of src.matchAll(/\.(append|prepend|replaceChildren|replaceWith|before|after)\(/g)) {
		if (args(src, m.index + m[0].length).some((a) => /(?<!\?)\?(?![.?])[\s\S]*:\s*(null|undefined)$/.test(a))) {
			found.push(src.slice(0, m.index).split("\n").length);
		}
	}
	return found;
}

test("the check sees a null passed to append()", () => {
	assert.deepEqual(nullArgs('box.append(h("p"), a && b\n\t? h("p", {}, "x, y") : null,\n\th("p"));'), [1]);
	assert.deepEqual(nullArgs('box.append(a ? h("p") : "", h("p", {}, a ? b : null));'), []);
});

test("no script passes null to append() or replaceChildren()", () => {
	const root = fileURLToPath(new URL("../static/js", import.meta.url));
	const bad = readdirSync(root, { recursive: true }).filter((f) => f.endsWith(".js"))
		.flatMap((f) => nullArgs(readFileSync(join(root, f), "utf8")).map((line) => `${f}:${line}`));
	assert.deepEqual(bad, []);
});
