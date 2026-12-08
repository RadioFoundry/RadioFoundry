// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the original firmware's name says about the radio (board.toml, docs/dev/board-registry.md): a build option's
// value (a value's stock_pattern, against the version the user picks) and the firmware line the factory set the radio
// up for (flash.factory_blocks, against a stock file's name). Patterns match the whole name. No DOM: the page calls it

// boards.py check keeps patterns to the syntax Python and JavaScript share; a bad one matches nothing, never throws
function full(pattern, name) {
	try {
		return new RegExp(`^(?:${pattern})$`).test(name);
	} catch {
		return false;
	}
}
const blockKey = (b) => `0x${b.addr.toString(16).toUpperCase()}`;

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

// Which factory blocks the radio has programmed ({"0x1FFF7960": true, ...}), read with readMem(addr, len); a block
// reads 0xFF throughout while blank. Only whether a block is blank leaves here, never its bytes
export async function programmedBlocks(blocks, readMem) {
	const out = {};
	for (const b of blocks || []) out[blockKey(b)] = (await readMem(b.addr, b.len)).some((x) => x !== 0xFF);
	return out;
}

// A stock file whose line needs a block the radio left blank while another block is programmed: the programmed
// blocks' line names, or null when nothing speaks against the file (no blocks known, an unread block, a name no
// block matches)
export function factoryBlockConflict(blocks, name, programmed) {
	if (!name || !programmed || !blocks?.length) return null;
	const need = blocks.find((b) => full(b.stock_pattern, name));
	if (!need || programmed[blockKey(need)] !== false) return null;
	const have = blocks.filter((b) => programmed[blockKey(b)] === true);
	return have.length ? have.map((b) => b.what).join(", ") : null;
}
