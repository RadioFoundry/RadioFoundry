// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor's offline copy (docs/dev/website.md, Offline editor): registers the service worker the site
// build writes at the site's root (site/templates/sw.js), which keeps the editor's files for a load with no network,
// looks for a newer build while the page stays open, and offers to install the editor as an app.

import { note } from "./diag.js";

// The browser looks at sw.js only on a page load, so an editor left open (above all the installed app) checks itself
const CHECK_MS = 60 * 60 * 1000;

// root: the way from the page to the site's root.
//   onUpdate()      a newer build's worker took over this page, which runs the older code until it reloads
//   onInstall(fn)   fn() shows the browser's install prompt; fn is null when there is nothing to offer
// Resolves to the registration, or to null where the browser has no service workers (a page not on https or
// localhost, some private windows) or refuses this one: the editor works the same without, online.
export async function keepOffline(root, { onUpdate = () => {}, onInstall = () => {}, workers = globalThis.navigator?.serviceWorker, win = globalThis } = {}) {
	offerInstall(onInstall, win);
	if (!workers) return null;
	// the first worker a page gets brings the code it already runs: only a later one is news
	let controlled = !!workers.controller;
	workers.addEventListener("controllerchange", () => {
		if (controlled) onUpdate();
		controlled = true;
	});
	let reg;
	try {
		reg = await workers.register(`${root}sw.js`);
	} catch (e) {
		note("offline copy: no service worker", { error: String(e?.message || e) });
		return null;
	}
	// rejects with no network, which is no news
	const check = () => reg.update().catch(() => {});
	win.document?.addEventListener("visibilitychange", () => {
		if (win.document.visibilityState === "visible") check();
	});
	win.addEventListener("online", check);
	win.setInterval(check, CHECK_MS);
	return reg;
}

// Chromium fires beforeinstallprompt where it can install the page and the page isn't installed. The event is kept for
// the editor's own button, which most users find sooner than the browser's.
function offerInstall(onInstall, win) {
	if (win.matchMedia?.("(display-mode: standalone)").matches) return;
	win.addEventListener("beforeinstallprompt", (e) => {
		// the browser's own banner: the toolbar's button asks instead
		e.preventDefault();
		onInstall(() => {
			// an event prompts once; the browser fires a new one if the user said no
			onInstall(null);
			return e.prompt();
		});
	});
	win.addEventListener("appinstalled", () => onInstall(null));
}
