// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The image stamp (docs/spec/image-stamp.md): the 32-byte record the flasher fills before it writes an image, here the
// radio's model. A port of tools/rfoundry/rfoundry/stamp.py. A release's manifest names the record's offset and its
// hash covers the blank image: verify the manifest first (manifest.js), then patch a copy. An image without one (a
// local build) is searched for the magic, which must appear once.

export const MAGIC = "RFoundryStmp";
export const SIZE = 32, VERSION = 1, MODEL_AT = 16, MODEL_MAX = 15;

export class StampError extends Error {
	constructor(message) {
		super(message);
		this.name = "StampError";
	}
}

export const validModel = (text) => typeof text === "string" && text.length > 0 && text.length <= MODEL_MAX && /^[\x20-\x7E]+$/.test(text);

function magicAt(image, off) {
	if (off < 0 || off + MAGIC.length > image.length) return false;
	for (let i = 0; i < MAGIC.length; i++) if (image[off + i] !== MAGIC.charCodeAt(i)) return false;
	return true;
}

// The record's offset in image, or null when the image has none (a build from before the stamp): the manifest's offset
// when it names one, else the one place the magic appears
export function find(image, manifest = null) {
	const st = manifest?.stamp;
	if (st) {
		const off = Number(st.offset);
		if (Number(st.size ?? SIZE) !== SIZE || !magicAt(image, off)) throw new StampError(`the manifest's image stamp at 0x${off.toString(16).toUpperCase()} holds no stamp record`);
		return off;
	}
	const offs = [];
	const first = MAGIC.charCodeAt(0);
	for (let i = image.indexOf(first); i >= 0 && i + MAGIC.length <= image.length; i = image.indexOf(first, i + 1))
		if (magicAt(image, i)) offs.push(i);
	if (offs.length > 1) throw new StampError(`the image stamp's magic appears ${offs.length} times: not a RadioFoundry image as built`);
	return offs.length ? offs[0] : null;
}

// The stamped model at off, "" when blank or malformed (as the radio reads it)
export function read(image, off) {
	if (off + SIZE > image.length || image[off + MAGIC.length] !== VERSION) return "";
	let s = "";
	for (let i = off + MODEL_AT; i < off + SIZE; i++) {
		if (image[i] === 0) return s;
		if (image[i] < 0x20 || image[i] > 0x7E) return "";
		s += String.fromCharCode(image[i]);
	}
	return "";
}

// A copy of image with model stamped in, or image itself when model is null. Throws StampError for an image with no
// stamp record, or a model the record can't hold
export function patch(image, model, manifest = null) {
	if (model == null) return image;
	if (!validModel(model)) throw new StampError(`model ${model}: the image stamp holds 1 to ${MODEL_MAX} printable ASCII characters`);
	const off = find(image, manifest);
	if (off === null) throw new StampError(`the image has no image stamp (a build from before it): it can't carry the model ${model}`);
	if (image[off + MAGIC.length] !== VERSION) throw new StampError(`the image stamp is version ${image[off + MAGIC.length]}; this flasher writes version ${VERSION}`);
	const out = image.slice();
	out.fill(0, off + MODEL_AT, off + SIZE);
	for (let i = 0; i < model.length; i++) out[off + MODEL_AT + i] = model.charCodeAt(i);
	return out;
}

// {model, why} the flasher stamps (docs/spec/image-stamp.md "Installers"), model null for none. stamp: the board's
// flash-boards.json entry ({default, looks, identity}, or null: the board stamps nothing). running: VERSION model= of
// the RadioFoundry the install replaces; identity: the original firmware's identity answer; look: the look id the user
// chose (null: the board's own card)
export function choose(stamp, { running = null, identity = null, look = null } = {}) {
	if (!stamp) return { model: null, why: null };
	if (validModel(running || "")) return { model: running, why: "running" };
	if (identity != null && Object.hasOwn(stamp.identity || {}, identity)) return { model: stamp.identity[identity], why: "identity" };
	if (look && Object.hasOwn(stamp.looks, look)) return { model: stamp.looks[look], why: "look" };
	return { model: stamp.default, why: "default" };
}

// The image the flasher writes: verified against its manifest already, stamped when the board stamps a model. An image
// without a record (a build from before the stamp) goes as it is
export function stampFor(stamp, image, manifest, ctx = {}) {
	const { model, why } = choose(stamp, ctx);
	if (model === null || find(image, manifest) === null) return { image, model: null, why: null };
	return { image: patch(image, model, manifest), model, why };
}

// stampFor for the flasher's state S (app.js): the board's models (S.board.stamp), the look card picked (S.look), and
// the model RadioFoundry reported when it runs on the radio now (S.now), unless the backend read one (running).
// identity: the original firmware's identity answer, where the backend read one
export function stampedImage(S, fw, { running = null, identity = null } = {}) {
	const now = S.now?.kind === "rfoundry" ? S.now.probe?.version?.model : null;
	return stampFor(S.board?.stamp, fw.image, fw.manifest, { running: running || now || null, identity, look: S.look ?? null });
}
