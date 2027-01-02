// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A fast codeplug write cut off, then tried again (docs/spec/cps-fast.md 3.8): the write session it left on the radio
// is ended when this page opened it, waited out when it can't tell, and never ended when another host is using it.
// Against the firmware's own engine (fastsim.mjs).

import { describe, test } from "node:test";
import assert from "node:assert/strict";
import { Link, frame } from "../static/js/flasher/link.js";
import { le32 } from "../static/js/flasher/bytes.js";
import { FAST, OP, Port, RADIOS, Radio, codeplug, differs, program, sleep, transport } from "./fastsim.mjs";

const T = { timeout: 50000 };
const old = codeplug("Old", 400), want = codeplug("New", 400);
let uid = 0x20;		// a radio of its own for every test: the page remembers them by chip UID
const radio = (o = {}) => new Radio({ image: old, uid: uid++, ...o });

describe("a fast write cut off", { concurrency: 6 }, () => {
	for (const staging of [true, false]) {
		for (const stage of ["BEGIN", "BLOCK", "DATA", "END", "COMMIT"]) {
			for (const nth of stage === "BLOCK" || stage === "END" ? [1, 3] : [1]) {
				test(`${staging ? "staged" : "direct"}, the port gone after ${stage} ${nth}: the next write goes through`, T, async () => {
					const r = radio({ staging });
					let n = 0;
					const cut = new Port(r, (d, op, port) => {
						if (op !== OP[stage] || ++n !== nth) return undefined;
						r.take(d);
						port.unplug();
						return "drop";
					});
					await assert.rejects(program(cut, want));
					assert.equal(n, nth);
					const t0 = Date.now();
					await program(new Port(r), want);
					// after BEGIN the page doesn't know whether the session is its own: it waits for the radio to end it
					if (stage !== "BEGIN") assert.ok(Date.now() - t0 < 6000, `${Date.now() - t0} ms`);
					assert.equal(differs(await r.flash(), want), -1);
				});
			}
		}
	}

	test("retries one after another, each cut off: the last one goes through", T, async () => {
		const r = radio();
		for (let i = 0; i < 4; i++)
			await assert.rejects(program(new Port(r, (d, op, port) => { if (op === OP.DATA) port.unplug(); }), want));
		await program(new Port(r), want);
		assert.equal(differs(await r.flash(), want), -1);
	});

	test("a session this page didn't open, left behind: waited out, not ended", T, async () => {
		const r = radio(), other = new Link(new Port(r), { timeout: 2000 });
		await other.request(FAST, Uint8Array.of(OP.BEGIN, 1));
		await other.request(FAST, Uint8Array.of(OP.BLOCK, ...le32(0x3000), 1, 100, 0, 0, 0, 0, 0));
		await other.s.close();
		const said = [];
		await program(new Port(r), want, { waiting: () => { said.push("waits"); return () => said.push("over"); } });
		assert.deepEqual(said, ["waits", "over"]);
		assert.equal(r.count(OP.ABORT), 0);
		assert.equal(differs(await r.flash(), want), -1);
	});

	test("our session gone by the next connection, and soon after another host opens one: that one isn't ended", T, async () => {
		const r = radio(), other = new Link(new Port(r), { timeout: 2000 });
		await assert.rejects(program(new Port(r, (d, o, port) => { if (o === OP.DATA) port.unplug(); }), want));
		await other.request(FAST, Uint8Array.of(OP.ABORT));
		await transport(new Port(r)).who(RADIOS);
		await other.request(FAST, Uint8Array.of(OP.BEGIN, 1));
		await program(new Port(r), want);
		assert.equal(r.count(OP.ABORT), 1, "only the one that ended ours");
		assert.equal(differs(await r.flash(), want), -1);
	});

	test("requests that nothing answers don't make a session ours for longer", T, async () => {
		const r = radio(), port = new Port(r), tr = transport(port);
		await tr.who(RADIOS);
		await tr.fl.begin(true);
		const at = tr.fl.sent;
		await sleep(20);
		port.request = () => "drop";
		await assert.rejects(tr.fl.op("block", [OP.BLOCK]));
		tr.fl.limits ??= { data: 1000 };
		assert.equal(await tr.fl.data(new Uint8Array(100), 1), false);
		assert.equal(tr.fl.sent, at);
		r.close();
	});

	for (const [what, op] of [["INFO", OP.INFO], ["the first STATUS", OP.STATUS]]) {
		test(`cut off, and the answer to ${what} lost on the next connection: it is asked again and the write goes through`, T, async () => {
			const r = radio();
			await assert.rejects(program(new Port(r, (d, o, port) => { if (o === OP.DATA) port.unplug(); }), want));
			let lost = 0;
			await program(new Port(r, (d, o) => (o === op && !lost++ ? "drop" : undefined)), want);
			assert.ok(lost > 1, "asked again");
			assert.equal(r.count(OP.ABORT), 1);
			assert.equal(differs(await r.flash(), want), -1);
		});
	}

	test("another host is writing: its session is left alone, and this write is refused", T, async () => {
		const r = radio(), other = new Link(new Port(r), { timeout: 2000 });
		other.seq = 0xA0;
		await other.request(FAST, Uint8Array.of(OP.BEGIN, 1));
		let busy = true;
		const work = (async () => {
			while (busy) {
				await other.request(FAST, Uint8Array.of(OP.STATUS));
				await sleep(300);
			}
		})();
		try {
			await assert.rejects(program(new Port(r), want), (e) => e.code === "write_refused" && /reason 6/.test(e.params.step));
		} finally {
			busy = false;
			await work;
		}
		assert.equal(r.count(OP.ABORT), 0);
		assert.equal((await other.request(FAST, Uint8Array.of(OP.STATUS)))[0], 1, "its session is still open");
		await other.request(FAST, Uint8Array.of(OP.COMMIT));
		assert.equal(differs(await r.flash(), old), -1);
	});

	for (const staging of [true, false]) {
		test(`${staging ? "staged" : "direct"}: another radio on the cable during the write: no ABORT goes to it`, T, async () => {
			const a = radio({ staging }), b = radio({ staging }), port = new Port(a);
			port.request = (d, op) => { if (op === OP.DATA && port.on === a) port.plug(b); };
			await assert.rejects(program(port, want));
			assert.equal(b.count(OP.ABORT), 0);
			assert.equal(differs(await b.flash(), old), -1);
			// back on the first radio, whose session this page left open
			await program(new Port(a), want);
			assert.equal(differs(await a.flash(), want), -1);
		});
	}

	for (const [what, o] of [["", {}], [", no chip UID", { uid: null }]]) {
		test(`another radio on the cable as the answer to BEGIN is lost${what}: nothing is written to it`, T, async () => {
			const a = radio(o), b = radio(o), port = new Port(a);
			port.request = (d, op) => {
				if (op !== OP.BEGIN || port.on !== a) return undefined;
				port.plug(b);
				return "drop";
			};
			await assert.rejects(program(port, want), (e) => e.code === "write_no_answer");
			assert.deepEqual([b.count(OP.ABORT), b.count(OP.BEGIN), b.count(OP.BLOCK)], [0, 0, 0]);
			assert.equal(differs(await b.flash(), old), -1);
		});
	}

	for (const op of [OP.DATA, OP.END]) {
		test(`no chip UID, swapped as ${op === OP.END ? "END" : "DATA"} is lost: no ABORT goes to the new radio, and the first one's session runs out`, T, async () => {
			const a = radio({ uid: null }), b = radio({ uid: null }), port = new Port(a);
			port.request = (d, o) => {
				if (o !== op || port.on !== a) return undefined;
				port.plug(b);
				return "drop";
			};
			await assert.rejects(program(port, want));
			assert.equal(b.count(OP.ABORT), 0);
			assert.equal(differs(await b.flash(), old), -1);
			await program(new Port(a), want);
			assert.equal(differs(await a.flash(), want), -1);
		});
	}

	test("a commit still running: nothing is read before it has ended", T, async () => {
		const r = radio();
		let left = 5, early = 0;
		r.reply = (b, op) => {
			if (op === OP.STATUS && left > 0) {
				left--;
				return frame(FAST | 0x80, b[3], Uint8Array.of(0, 3, 1, 9, 0, 1, 0, 0));
			}
			if (left > 0 && (op === OP.SUMS || op === OP.READ)) early++;
			return b;
		};
		const said = [], tr = transport(new Port(r), { waiting: () => { said.push("waits"); return () => said.push("over"); } });
		await tr.who(RADIOS);
		await tr.read({ iddb: false });
		assert.deepEqual([left, early], [0, 0]);
		assert.deepEqual(said, ["waits", "over"]);
		r.close();
	});

	test("a commit that never ends: the connection fails, and nothing is read from a codeplug that isn't whole", T, async () => {
		const r = radio();
		let reads = 0;
		r.reply = (b, op) => {
			if (op === OP.SUMS || op === OP.READ) reads++;
			return op === OP.STATUS ? frame(FAST | 0x80, b[3], Uint8Array.of(0, 3, 1, 0, 0, 0, 0, 0)) : b;
		};
		const said = [], tr = transport(new Port(r), { waiting: () => { said.push("waits"); return () => said.push("over"); } });
		await assert.rejects(tr.who(RADIOS), (e) => e.code === "write_no_answer");
		assert.equal(reads, 0);
		assert.deepEqual(said, ["waits", "over"]);
		r.close();
	});

	test("Stop during a write: the session is ended at once", T, async () => {
		const r = radio(), tr = transport(new Port(r)), stop = new AbortController();
		await tr.who(RADIOS);
		const have = await tr.read({ iddb: false });
		await assert.rejects(tr.write(want, have, { signal: stop.signal, progress: () => stop.abort() }), (e) => e.code === "stopped");
		assert.equal(r.count(OP.ABORT), 1);
		await program(new Port(r), want);
		assert.equal(differs(await r.flash(), want), -1);
	});
});
