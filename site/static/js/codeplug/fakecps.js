// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated RadioFoundry radio as the codeplug editor sees it: the debug link VERSION answer and the open-firmware CPS
// (reads, sector writes, C 5), on a data flash with the codeplug at a base address. Writes outside the codeplug's
// room are refused as the radio refuses them (cps-protocol.md 2.3). For the tests and the page's #sim mode.

import { concat } from "../flasher/bytes.js";
import { frame, parseFrames } from "../flasher/link.js";
import { KV_ADDR, KV_SIZE, decodeArea } from "./kv.js";

export class FakeCpsRadio {
	// foreign: the settings region still holds another firmware's data until a STORAGE CLAIM (settings-store.md 5).
	// uid: the byte the chip UID is filled with (INFO_CHIP), so two radios can be told apart. features: VERSION's list
	// (IDDB_COMPACT for a radio that reads a format C ID database; no CPS_FAST: this radio speaks only the CPS).
	// release: VERSION's release, for a radio that runs one. gitTime: VERSION's git_time, 0 for none. noMap: a memory chip
	// smaller than the board's flash map needs: no settings region (STORAGE answers unavailable). region: the STORAGE
	// INFO region byte instead of ours or foreign (0: a map whose flash didn't start). radioInfo: area 9
	// answered, with the chip's size (core/cps/cps_openfw.c). rangeForeign: null a build whose STORAGE INFO ends
	// before the flags byte; true an ID database range holding foreign data until a claim, false one that is ours
	constructor({ board = "DM-1701", base = 0, end = 0xE00000, size = 0x1000000, image = null, cable = false, foreign = false, uid = 0x11,
		features = "FM,DMR", release = null, gitTime = 0, noMap = false, radioInfo = false, region = null, rangeForeign = null } = {}) {
		Object.assign(this, { board, base, end, cable, foreign, uid, features, release, gitTime, noMap, radioInfo, region, rangeForeign });
		this.spi = new Uint8Array(size).fill(0xFF);
		if (image) this.spi.set(image.subarray(0, Math.min(image.length, end - base)), base);
		this.writes = [];		// [addr, length] of every X 2
		this.commits = 0;
		this.reloads = 0;
		this.readBytes = 0;
	}

	// At the commit of the settings area's sector: the radio keeps its own area when it is valid and the sector written
	// isn't, or when it is of a newer version (codeplug-settings.md 6). The commit is acknowledged either way
	keepsArea() {
		const own = decodeArea(this.spi.subarray(this.base, this.base + KV_ADDR + KV_SIZE)).state;
		const sent = new Uint8Array(KV_ADDR + KV_SIZE);
		sent.set(this.sector, KV_ADDR);
		return own === "newer" || (own === "valid" && decodeArea(sent).state !== "valid");
	}

	writable(a, n) {
		const ee = a >= this.base && a + n <= this.base + 0x10000;
		const fl = a >= this.base + 0x20000 && a + n <= this.end;
		return ee || fl;
	}

	answer(req) {
		if (req[0] === 0xA5) {
			const f = parseFrames(req)[0];
			if (f?.cmd === 0x02) {
				const text = `proto=1\ngit=0123abcd\n${this.gitTime ? `git_time=${this.gitTime}\n` : ""}${this.release ? `release=${this.release}\n` : ""}board=${this.board}\nfeatures=${this.features}\ncodec=present\n`;
				return frame(0x82, f.seq, concat(new Uint8Array([0]), new TextEncoder().encode(text)));
			}
			const ok = (...b) => frame(f.cmd | 0x80, f.seq, new Uint8Array([0, ...b]));
			if (f?.cmd === 0x0B) return ok(...new Uint8Array(28).fill(this.uid));	// INFO_CHIP: the UID's low word 0x11111111 by default
			if (f?.cmd === 0x0F && this.noMap) return frame(0x8F, f.seq, new Uint8Array([4]));
			const range = !this.foreign && this.rangeForeign === true;
			if (f?.cmd === 0x0F && f.payload[0] === 0) {
				return ok(this.region ?? (this.foreign ? 2 : 1), 0, ...new Uint8Array(24), ...(this.rangeForeign === null ? [] : [range ? 1 : 0]));
			}
			if (f?.cmd === 0x0F && f.payload[0] === 2) {
				const any = this.foreign || range;
				if (!any || f.payload[1] !== this.uid) return frame(0x8F, f.seq, new Uint8Array([any ? 7 : 4, 1]));
				if (this.foreign) this.foreign = false;
				else this.rangeForeign = false;
				this.claims = (this.claims || 0) + 1;
				return ok();
			}
			return frame((f?.cmd ?? 0) | 0x80, f?.seq ?? 0, new Uint8Array([1]));
		}
		if (req[0] === 0x52) {
			const addr = ((req[2] << 24) | (req[3] << 16) | (req[4] << 8) | req[5]) >>> 0, len = (req[6] << 8) | req[7];
			if (req[1] === 9 && this.radioInfo) {
				const d = new Uint8Array(46);
				d[0] = 3;
				d[4] = 6;
				d.set(new TextEncoder().encode("0123abcd"), 8);
				d.set(new TextEncoder().encode("20261101120000"), 24);
				d[40] = Math.log2(this.spi.length);
				d[41] = 0x40;
				return concat(new Uint8Array([0x52, 0, 46]), d);
			}
			if (req[1] !== 1 || len === 0 || addr + len > this.spi.length) return new Uint8Array([0x2D]);
			this.readBytes += len;
			return concat(new Uint8Array([0x52, len >> 8, len & 0xFF]), this.spi.subarray(addr, addr + len));
		}
		if (req[0] === 0x58) {
			if (req[1] === 1) {
				if (this.foreign || this.sector) {
					this.sector = null;	// a sector still pending is dropped with the refusal, as the radio does
					return new Uint8Array([0x2D]);
				}
				this.pending = ((req[2] << 16) | (req[3] << 8) | req[4]) * 4096;
				this.sector = this.spi.slice(this.pending, this.pending + 4096);
				return req.subarray(0, 2);
			}
			if (req[1] === 2 && this.sector) {
				const addr = ((req[2] << 24) | (req[3] << 16) | (req[4] << 8) | req[5]) >>> 0, len = (req[6] << 8) | req[7];
				if (addr < this.pending || addr + len > this.pending + 4096 || !this.writable(addr, len)) {
					this.sector = null;	// a refusal drops the pending sector (open-firmware-cps.md 2.2)
					return new Uint8Array([0x2D]);
				}
				this.sector.set(req.subarray(8, 8 + len), addr - this.pending);
				this.writes.push([addr, len]);
				return req.subarray(0, 2);
			}
			if (req[1] === 3 && this.sector) {
				if (this.pending !== this.base + KV_ADDR || !this.keepsArea()) this.spi.set(this.sector, this.pending);
				this.sector = null;
				this.commits++;
				return req.subarray(0, 2);
			}
			return new Uint8Array([0x2D]);
		}
		if (req[0] === 0x43) {
			if (req[1] === 5) this.reloads++;
			return new Uint8Array([0x2D]);
		}
		return new Uint8Array([0x2D]);
	}

	// A stream as SerialStream offers it (buf, clear, take, write, close)
	stream() {
		const radio = this;
		const s = {
			buf: new Uint8Array(0),
			clear() { s.buf = new Uint8Array(0); },
			take(n) {
				const o = s.buf.slice(0, n);
				s.buf = s.buf.slice(n);
				return o;
			},
			async write(data) {
				s.buf = concat(s.buf, radio.answer(data));
			},
			async close() {},
		};
		return s;
	}
}
