// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor's offline copy (docs/dev/website.md, Offline editor): registers the service worker the site
// build writes at the site's root (site/templates/sw.js), which keeps the editor's files for a load with no network.

import { note } from "./diag.js";

// root: the way from the page to the site's root. Resolves to the registration, or to null where the browser has no
// service workers (a page not on https or localhost, some private windows) or refuses this one: the editor works the
// same without, online.
export async function keepOffline(root, workers = globalThis.navigator?.serviceWorker) {
	if (!workers) return null;
	try {
		return await workers.register(`${root}sw.js`);
	} catch (e) {
		note("offline copy: no service worker", { error: String(e?.message || e) });
		return null;
	}
}
