// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

import {
	AMSAT_BULLETIN, buildTleBundle, DEFAULT_SELECTED_IDS, MAX_SELECTED_PROFILES, filterFmSatellites,
	isProviderUrl, oldestTleDays, parseTleCatalog, parseTleFile, SATELLITES,
} from "./satellite-tle.js";
import { pushSatelliteBundle } from "./satellite-radio.js";
import {
	Link, SerialStream, RFOUNDRY_USB, CABLES, browserErrorKey, noDeviceChosen, probe, serialApi, serialSupported,
} from "./flasher/link.js";
import { page } from "./i18n.js";

const { t } = page;
const fileInput = document.getElementById("satellite-tle-file");
const amsatButton = document.getElementById("tle-amsat");
const options = document.getElementById("satellite-tle-options");
const buildButton = document.getElementById("satellite-tle-build");
const pushButton = document.getElementById("satellite-tle-push");
const status = document.getElementById("satellite-tle-status");
const providerInput = document.getElementById("tle-provider");
const searchInput = document.getElementById("satellite-tle-search");
const profileById = new Map(SATELLITES.map((satellite) => [satellite.id, satellite]));
const RADIO_PORT_FILTERS = [RFOUNDRY_USB, ...CABLES];
// a file's TLEs this old get a hint to load newer ones: the age at which the radio warns (core/ui/ui_satellite.c)
const OLD_TLE_DAYS = 14;
let catalog = null;
let usingAmsat = false;
// the frequencies saved in an open bundle, by catalog ID; they win over the built-in ones
let savedProfiles = new Map();
const selected = new Set(DEFAULT_SELECTED_IDS);

function selectedIds() {
	return [...selected];
}

function builtInProfile(id) {
	const satellite = profileById.get(id);
	if (!satellite) throw new Error(`NORAD ${id}: no FM frequency profile is available`);
	return { catalog_id: id, rx_hz: satellite.rxHz, tx_hz: satellite.txHz, tx_tone_tenths: satellite.toneHz };
}

function profileOf(id) {
	return savedProfiles.get(id) || builtInProfile(id);
}

// The selected satellites, by the page's own names, whose frequencies or tone a bundle changes
function changedProfiles() {
	return selectedIds().filter((id) => {
		const own = builtInProfile(id), used = profileOf(id);
		return Object.keys(own).some((key) => own[key] !== used[key]);
	}).map((id) => profileById.get(id).name);
}

function makeBundle(source = catalog) {
	if (!isProviderUrl(providerInput.value.trim()))
		throw new Error("Catalog URL must use HTTPS and contain no credentials or fragment");
	return buildTleBundle(source, selectedIds(), { provider: new URL(providerInput.value.trim()).href, profiles: selectedIds().map(profileOf) });
}

function showReadyState() {
	const selected = selectedIds();
	buildButton.disabled = true;
	pushButton.disabled = true;
	if (!catalog) {
		status.textContent = t("tools.satellite.status.pick");
		return;
	}
	if (!selected.length) {
		status.textContent = t("tools.satellite.status.none");
		return;
	}
	if (selected.length > MAX_SELECTED_PROFILES) {
		status.textContent = t("tools.satellite.status.limit");
		return;
	}
	try {
		makeBundle();
		buildButton.disabled = false;
		pushButton.disabled = false;
		status.textContent = t("tools.satellite.status.ready", { n: selected.length });
		const days = usingAmsat ? 0 : oldestTleDays(catalog.filter((record) => selected.includes(record.catalog_id)));
		if (days >= OLD_TLE_DAYS) status.textContent += ` ${t("tools.satellite.status.old", { days })}`;
		const changed = changedProfiles();
		if (changed.length) status.textContent += ` ${t("tools.satellite.status.changed", { names: changed.join(", ") })}`;
	} catch (error) {
		status.textContent = t("tools.satellite.status.invalid", { error: error.message });
	}
}

function renderOptions() {
	const records = filterFmSatellites(catalog || SATELLITES.map((satellite) => ({
		catalog_id: satellite.id, name: satellite.name,
	})));
	const query = searchInput.value.trim().toLocaleLowerCase();
	const matching = records.filter((record) => `${record.name} ${record.catalog_id}`.toLocaleLowerCase().includes(query));
	for (const record of matching) {
		const profile = profileOf(record.catalog_id);
		const row = document.createElement("div");
		row.className = "tle-profile";
		row.dataset.id = String(record.catalog_id);
		const checkbox = document.createElement("input");
		checkbox.type = "checkbox";
		checkbox.value = String(record.catalog_id);
		checkbox.id = `tle-satellite-${record.catalog_id}`;
		checkbox.checked = selected.has(record.catalog_id);
		checkbox.addEventListener("change", () => {
			if (checkbox.checked && selected.size >= MAX_SELECTED_PROFILES) {
				checkbox.checked = false;
				status.textContent = t("tools.satellite.status.limit");
				return;
			}
			if (checkbox.checked) selected.add(record.catalog_id);
			else selected.delete(record.catalog_id);
			showReadyState();
		});
		const name = document.createElement("label");
		name.className = "tle-profile-name";
		name.htmlFor = checkbox.id;
		name.textContent = record.name;
		const detail = document.createElement("small");
		detail.className = "tle-profile-detail";
		detail.textContent = t("tools.satellite.option", { id: record.catalog_id, rx: (profile.rx_hz / 1e6).toFixed(3),
			tx: (profile.tx_hz / 1e6).toFixed(3) });
		row.append(checkbox, name, detail);
		options.append(row);
	}
	if (!matching.length) {
		const empty = document.createElement("p");
		empty.className = "small muted";
		empty.textContent = t("tools.satellite.no_matches");
		options.append(empty);
	}
}

function loadText(text, provider, fromAmsat) {
	const file = parseTleFile(text);
	catalog = file.records;
	savedProfiles = file.profiles;
	usingAmsat = fromAmsat;
	providerInput.value = file.provider ?? provider;
	const available = new Set(filterFmSatellites(catalog).map((record) => record.catalog_id));
	if (file.bundle) {
		// a bundle is a saved selection
		selected.clear();
		for (const id of available) selected.add(id);
		searchInput.value = "";
	} else for (const id of selected) if (!available.has(id)) selected.delete(id);
	options.replaceChildren();
	renderOptions();
	showReadyState();
	const skipped = catalog.length - available.size;
	if (file.bundle && skipped) status.append(" ", t("tools.satellite.status.skipped", { n: skipped }));
}

async function fetchAmsatText() {
	let response;
	try {
		response = await fetch("/api/amsat-tle", { cache: "no-store", headers: { Accept: "text/plain" } });
	} catch (error) {
		throw new Error(t("tools.satellite.status.fetch_failed", { status: error.message }));
	}
	if (!response.ok) {
		throw new Error(response.status === 404
			? t("tools.satellite.status.api_not_found")
			: t("tools.satellite.status.fetch_failed", { status: response.status }));
	}
	const text = await response.text();
	if (new TextEncoder().encode(text).length > 1000000)
		throw new Error(t("tools.satellite.status.too_large"));
	return text;
}

async function refreshAmsat() {
	if (!usingAmsat) return;
	status.textContent = t("tools.satellite.status.fetching");
	const refreshed = parseTleCatalog(await fetchAmsatText());
	makeBundle(refreshed);
	catalog = refreshed;
}

// After a source that couldn't be read: nothing to push, and the list shows the page's own frequencies again
function dropCatalog() {
	catalog = null;
	savedProfiles = new Map();
	options.replaceChildren();
	renderOptions();
	buildButton.disabled = true;
	pushButton.disabled = true;
}

function setPushProgress(step) {
	status.textContent = t(`tools.satellite.status.radio_${step}`);
}

function setBusy(busy) {
	for (const control of [amsatButton, fileInput, providerInput, searchInput, buildButton, pushButton,
		...options.querySelectorAll("input")])
		control.disabled = busy;
}

amsatButton.addEventListener("click", async () => {
	setBusy(true);
	status.textContent = t("tools.satellite.status.fetching");
	try {
		loadText(await fetchAmsatText(), AMSAT_BULLETIN, true);
	} catch (error) {
		dropCatalog();
		status.textContent = error.message;
	} finally {
		setBusy(false);
		const result = status.textContent;
		showReadyState();
		status.textContent = result;
	}
});

fileInput.addEventListener("change", async () => {
	const file = fileInput.files?.[0];
	if (!file) return;
	if (file.size > 1000000) {
		dropCatalog();
		status.textContent = t("tools.satellite.status.too_large");
		return;
	}
	// no push while the file is read: it would mix this file with the last one
	setBusy(true);
	let text, failure;
	try {
		text = await file.text();
	} catch (error) {
		failure = error;
	}
	setBusy(false);
	fileInput.value = "";	// so that choosing the same file again opens it again
	try {
		if (failure) throw failure;
		loadText(text, providerInput.value.trim() || AMSAT_BULLETIN, false);
	} catch (error) {
		dropCatalog();
		status.textContent = t("tools.satellite.status.read_failed", { error: error.message });
	}
});

providerInput.addEventListener("input", showReadyState);

buildButton.addEventListener("click", async () => {
	setBusy(true);
	try {
		await refreshAmsat();
		const bundle = makeBundle();
		const filename = `satellites-${new Date().toISOString().slice(0, 10)}.json`;
		const url = URL.createObjectURL(new Blob([`${JSON.stringify(bundle, null, 2)}\n`], { type: "application/json" }));
		const link = Object.assign(document.createElement("a"), { href: url, download: filename });
		link.click();
		setTimeout(() => URL.revokeObjectURL(url), 10000);
		status.textContent = t("tools.satellite.status.done", { name: filename });
	} catch (error) {
		status.textContent = t("tools.satellite.status.invalid", { error: error.message });
	} finally {
		setBusy(false);
		const result = status.textContent;
		showReadyState();
		status.textContent = result;
	}
});

renderOptions();

// every: every serial port in the chooser, for a cable whose USB ID isn't in CABLES
async function push(every) {
	let stream;
	let succeeded = false, unlisted = false;
	setBusy(true);
	try {
		setPushProgress("connecting");
		if (!serialSupported()) throw new Error(t("flash.err.no_serial"));
		const port = await serialApi().requestPort(every ? {} : { filters: RADIO_PORT_FILTERS });
		await refreshAmsat();
		const bundle = makeBundle();
		stream = await SerialStream.open(port);
		const link = new Link(stream);
		setPushProgress("checking");
		if (!await probe(link)) throw new Error(t("tools.satellite.status.radio_not_found"));
		await pushSatelliteBundle(link, bundle, setPushProgress);
		succeeded = true;
	} catch (error) {
		const browserError = browserErrorKey(error);
		unlisted = !every && noDeviceChosen(error);
		status.textContent = t("tools.satellite.status.push_failed", {
			error: error.translationKey ? t(error.translationKey, error.translationParams)
				: browserError ? t(browserError) : error.message,
		});
	} finally {
		if (stream) await stream.close();
		setBusy(false);
		if (succeeded) {
			buildButton.disabled = false;
			pushButton.disabled = false;
		} else {
			const failure = status.textContent;
			showReadyState();
			status.textContent = failure;
			if (unlisted) status.append(" ", allPortsLink());
		}
	}
}

function allPortsLink() {
	const a = document.createElement("a");
	a.href = "#";
	a.textContent = t("flash.c7.connect.all_ports");
	a.addEventListener("click", (event) => {
		event.preventDefault();
		push(true);
	});
	return a;
}

pushButton.addEventListener("click", () => push(false));
showReadyState();
searchInput.addEventListener("input", () => {
	options.replaceChildren();
	renderOptions();
	showReadyState();
});
