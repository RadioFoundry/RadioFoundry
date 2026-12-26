// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The registry's radios (data/radios.json) for opening a codeplug file: where each radio keeps its codeplug.

const TIMEOUT_MS = 20000;	// a connection that stalls counts as failed: every file waits for this
let loaded = null;

// The radios, or null when they can't be loaded. root: the site's root. Loaded once; a failed load is tried again on
// the next call
export function loadRadios(root = "") {
	loaded ??= fetch(`${root}data/radios.json`, { signal: AbortSignal.timeout(TIMEOUT_MS) })
		.then((r) => (r.ok ? r.json() : null))
		.then((d) => (d?.radios?.length ? d.radios : null))
		.catch(() => null)
		.then((radios) => {
			if (!radios) loaded = null;
			return radios;
		});
	return loaded;
}
