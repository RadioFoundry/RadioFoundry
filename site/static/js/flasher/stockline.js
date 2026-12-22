// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the original firmware's version says about the radio (board.toml, docs/dev/board-registry.md): a build option's
// value (its stock_pattern, against the version the user picks). Patterns match the whole name. No DOM: the page calls it

// boards.py check keeps patterns to the syntax Python and JavaScript share; a bad one matches nothing, never throws
function full(pattern, name) {
	try {
		return new RegExp(`^(?:${pattern})$`).test(name);
	} catch {
		return false;
	}
}

// The build option an original firmware version settles, when it contradicts the chosen one: [option, value] or null.
// options: radios.json flash.build_options; chosen: {name: value id}
export function stockOptionMismatch(options, chosen, version) {
	if (!version) return null;
	for (const o of options || []) {
		const v = o.values.find((x) => x.stock_pattern && full(x.stock_pattern, version));
		if (v && chosen?.[o.name] && chosen[o.name] !== v.id) return [o, v];
	}
	return null;
}
