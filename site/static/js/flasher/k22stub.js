// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Updating a K22F radio that already runs RadioFoundry without its update mode (docs/spec/stub-k22f.md): the segments of
// its images and the install, on f4stub.js's client with its k22f target. The radio's facts and the loader image are the
// other targets' (data/flash-boards.json f4stub.boards, data/f4-stub.json).
//
// The radio's loader below the application and the last flash sector are never written, so update mode always remains.
// Unverified: nothing here has run on a radio.

import { hex } from "./bytes.js";
import { StubError } from "./stub.js";

// [[addr, bytes]] for an image from the application base (stub/f4stub.py load_segments): the application alone, or for
// an image merged with the codec (what k22fcodec.js merge() gives, ending at codec_image_end) the application and the
// whole codec area, the rest of it counted erased
export function k22Segments(board, data) {
	const [lo, hi] = board.codec, base = board.app_base;
	if (base + data.length <= lo) return [[base, data]];
	const end = board.codec_image_end ?? hi;
	if (base + data.length !== end)
		throw new StubError(`the image runs to ${hex(base + data.length)}: one merged with the codec runs to ${hex(end)}, the application alone ends before ${hex(lo)}`);
	const cut = lo - base;
	let n = cut;
	while (n > 0 && data[n - 1] === 0xFF) n--;
	const area = new Uint8Array(hi - lo).fill(0xFF);
	area.set(data.subarray(cut));
	return [[base, data.slice(0, n)], [lo, area]];
}

// Install image (from the application base) through a loader already entered: the board record first (its echo checked),
// then only the sectors that differ, in the interlock's order, verified by CRC. The application alone leaves the codec
// area as it is; the sector the application ends in also holds the codec's first bytes, which are read back, handed to
// onKept(sector) and written again unchanged. keptFrom: F4Stub.writeImage's. Returns {written, same}.
export async function k22Install(stub, image, opts = {}) {
	const segs = k22Segments(stub.board, image);
	await stub.configure();
	return stub.writeImage(stub.board.owned, segs, opts);
}
