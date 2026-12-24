// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The registry's radios (data/radios.json) for opening a codeplug file: where each radio keeps its codeplug.

let loaded = null;

// The radios, or null when they can't be loaded. root: the site's root. Loaded once; a failed load is tried again on
// the next call
export function loadRadios(root = "") {
	loaded ??= fetch(`${root}data/radios.json`)
		.then((r) => (r.ok ? r.json() : null))
		.then((d) => (d?.radios?.length ? d.radios : null))
		.catch(() => null)
		.then((radios) => {
			if (!radios) loaded = null;
			return radios;
		});
	return loaded;
}
