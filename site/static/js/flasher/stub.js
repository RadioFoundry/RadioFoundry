// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The C7 stub over WebSerial: flash access for the HR_C7000 radios (DM-32UV, DM-1801 Pro, DB25-D) through the RAM
// monitor stub/stubtool.py loads, ported from that tool (its protocol, its retries, its checks). One image, the universal
// stub, serves every radio: it copies itself to its run address wherever it was loaded, and the page sends it the
// board's profile (CONFIG) after HELLO and checks the echo before any write. Two ways to get the stub running:
//
//   boot ROM   radio off, cable in, then switched on: the SoC's serial boot ROM greets the host and takes the stub
//   from RadioFoundry   a running RadioFoundry built with CONFIG_STUB_ENTRY=y takes it over its debug link (docs/spec/debuglink.md 3.18)
//
// Then the stub reads both flash chips (every 4 KB sector checked against the radio's own CRC-32) and writes the
// program flash's application area, 0xC000 up; the bootloader below it is never written, and the boot ROM is in the
// chip, so a radio can always be loaded again whatever is in its flash.

import { be32, concat, crc32, le32, sleep, u32le } from "./bytes.js";
import { decodeBlock } from "./lz4.js";
import { CMD, CableError, Link, LinkError, crc16, moreData } from "./link.js";
import * as protect from "./protect.js";
import { isRadioUsb } from "./adapter.js";

// USB-serial chips known to take the boot ROM load well (adapter.js names a cable by these)
const GOOD_CHIPS = ["FTDI", "CP210x", "PL2303"];

// code: what kind of failure, for the page's next offer ("rom-late": the boot ROM stopped waiting for the answer to its
// greeting; "rom-booted": the radio started its firmware and no greeting was seen)
export class StubError extends Error {
	constructor(message, code = null) {
		super(message);
		this.code = code;
	}
}
// A damaged, short or missing frame, or a sector that failed its CRC: worth asking again
export class FrameError extends StubError {}
// The NAND's ECC failed on the sector being read (status ECC): not worth asking again
class EccError extends StubError {}
// An install stopped after its first write and its tries ran out: the radio has no complete firmware, and the loader
// still runs, so Try Again (the same write against the same loader) finishes it
export class UncommittedError extends StubError {
	constructor(message, cause) {
		super(message, "uncommitted");
		this.cause = cause;
	}
}

// The link check (stubtool.py check_link; a failure on a radio whose firmware is complete is CableError "unreliable",
// with nothing erased or written): full-size frames to the radio and CRC-checked reads back, LINK_CHECK_ROUNDS rounds or
// until LINK_CHECK_BYTES moved, whichever is more, but never past LINK_CHECK_MS once its first round is done;
// LINK_CHECK_LOST lost replies pass, and as many damaged frames on the radio's own USB port
export const LINK_CHECK_BYTES = 256 * 1024, LINK_CHECK_MS = 5000, LINK_CHECK_ROUNDS = 2, LINK_CHECK_LOST = 1;
export const INSTALL_TRIES = 3;	// runs of the one write path in an install, the first included (stubtool.py INSTALL_TRIES)
// checkLink reads the program flash's bootloader area, below every board's application start (stubtool.py LINK_READ_AT)
export const LINK_READ_AT = 0x1000, LINK_READ_END = 0xC000;

// A request turned down for what it is (wrong image, wrong radio, a protected or codec sector), before anything is
// written: the same again gives the same answer, so keepWriting passes it on as it is (stubtool.py Refusal)
export const refusal = (message, extra = {}) => Object.assign(new StubError(message), { refusal: true }, extra);
// A failure of the link itself (a port gone, a damaged or missing frame, no reply), which a reconnect can mend; every
// other error (the radio's or the tool's own answer, a bug such as a TypeError) is not (stubtool.py is_transport).
// LINK_ERRORS: the names Web Serial and WebUSB give a lost or broken connection, and link.js's cable fault
const LINK_ERRORS = new Set(["NetworkError", "NotFoundError", "BreakError", "FramingError", "ParityError", "BufferOverrunError", "CableError"]);
export const isTransport = (e) => e instanceof FrameError || e?.transport === true || (!(e instanceof StubError) && LINK_ERRORS.has(e?.name));

const notFinished = (cause, tried, lost = false) => new UncommittedError(`the install did not finish (${cause.message}${lost ? "; then the loader did not answer again" : ""}), and ${tried} ${tried === 1 ? "try" : "tries"} did not get it done`, cause);

// Run an install through its one write path (write(): only the sectors that differ are written, each checked) and,
// when the link drops after a run of this install erased or wrote (stub.runWrote), get the link back and run it again: the loader
// still runs from RAM and holds the radio's power, and the next run writes only what still differs. Each run and each
// reconnect that fails uses one of `tries`. A refusal, a stop by the user or any failure while the firmware is complete
// (stub.mayBeIncomplete() false) passes on as it is. Any other failure on a radio that may have no complete firmware ends at
// once in an UncommittedError carrying what stopped the install (never a reconnect's advice: the page says what to do)
export async function keepWriting(stub, write, { tries = INSTALL_TRIES, log = () => {} } = {}) {
	let tried = 0;
	stub.runWrote = false;	// any run since the first erase: a rerun's read-only phase may fail and be tried again
	for (;;) {
		tried++;
		let last;
		try {
			return await write();
		} catch (e) {
			if (e.refusal || !stub.mayBeIncomplete() || e.message === "stopped") throw e;
			if (!(stub.runWrote && isTransport(e))) throw e instanceof UncommittedError ? e : notFinished(e, tried);
			last = e;
		}
		let back = false, lost = false;
		while (tried < tries) {
			log(`the install stopped (${last.message}); the loader still runs, so the install carries on (try ${tried + 1} of ${tries})`);
			try {
				await stub.reconnect();
				back = true;
				break;
			} catch (e2) {
				tried++;
				lost = true;
			}
		}
		if (!back) throw notFinished(last, tried, lost);
	}
}

// how long a stopped install waits for the loader to answer again, as stubtool.py RECONNECT_S
export const RECONNECT_MS = 20000;
export const SECTOR = 4096, PAGE = 256, WINDOW = 16, PACK = 16, CHUNK = 1024, ROM_BLOCK = 256;
export const OK = 0x05, BADSUM = 0x0A, BADOP = 0x0B, SPITIMEOUT = 0x0C, TOOLONG = 0x0E, NOWEL = 0x0F;
// A sector read or checksum of the SPI NAND (NAND_FLAG): a page of it has more bit errors than the chip's ECC corrects
// (its status feature reads ECC 2). It reads the same every time, so it is never asked for again: Stub.nandRaw takes
// the page as the chip holds it instead
export const ECC = 0x0D;
const NAND_PAGE = 2048;
export const WRITE_VERSION = 7;	// the stub has op 0x0E (WRITE): a sector erased, programmed and read back in one request
export const SSI_PROG = 0x04000000, SSI_DATA = 0x140A0000;
export const QUAD_ENABLE = 0x1100005C, LCSFC_BAUDR = 0x11000030, SYS_SOFT_RSTN = 0x11000000, TIMER2_VALUE = 0x14000018;
export const WDT_LOCK = 0x14010000, WDT_EN = 0x14010010, WDT_KEY = 0x5ADA7200;
// RadioFoundry's restart-cause mark (docs/spec/crash-log.md 1.3; stubtool.py CRASH_SOFT_MARK): the reset was asked for
export const CRASH_SOFT_MARK = 0x18007EF4, CRASH_BOOT_SOFT = 0x54464F53;
export const STUB_MAGIC = 0x42533743, DL_STUB = 0x1A;
// DL_CMD_RX2: the second SoC of a radio with two (the GD-88), reached through the first (docs/spec/debuglink.md 3.22)
export const DL_RX2 = 0x1E, RX2_F = { present: 1, up: 2, bridge: 4, restart: 8, forward: 16 };
// The end of a pass-through: these 4 bytes alone, with quiet on the cable before and after (docs/spec/rx2-link.md 4.1;
// the spec asks for 2 ms or more)
export const BRIDGE_EXIT = [0x7E, 0xE7, 0x81, 0x18], BRIDGE_QUIET_MS = 20, PASS_EXIT_TRIES = 3;
// PASS (op 0x0F, stub protocol 8): the stub on the first SoC passes the cable through to its UART to the second, until
// the same exit sequence (stub/README.md). PASS_IDLE_MS 0: nothing else ends it, however long the page waits
export const OP_PASS = 0x0F, PASS_IDLE_MS = 0, PASS_GUARD_MS = 10;
// The rate an HR_C7000 UART really runs at for a nominal one: its clock over 16 times the nearest whole divisor (no
// fractional divider). PASS forwards byte by byte through 16-byte FIFOs, so the cable must run at this rate: at 36 MHz
// 115200 is 112500, and a 4 KB frame sent 2.3 % fast overflows the first SoC's FIFO (docs/spec/rx2-link.md 4.2). A rate
// within PASS_RATE_SLACK of the cable's is left alone. null when the clock can't be right
export const PASS_RATE_SLACK = 0.005;
// While passing, the cable is fed at most this share of the UARTs' rate (SerialStream.pace)
export const PASS_PACE = 0.96;
export function wholeRate(hz, nominal) {
	if (!(hz > 1e6 && hz < 4e8)) return null;
	return Math.floor(hz / (16 * Math.max(1, Math.round(hz / (16 * nominal)))));
}
// The radio's timer against this computer's clock, from samples {s, r, v}: the request went out at s, the reply was in at
// r (ms), and the timer (counting down) read v in between. The clock in whole MHz, which every APB clock here is, or null
// while the samples leave a doubt. Either of two proofs will do:
// - bounds: each reading was taken between its s and r, so every pair of samples limits the clock from both sides, and
//   one whole MHz is left. Slow computers and cables only make this take longer. CLOCK_GRAIN: a browser's clock may
//   step by 1 ms
// - agreement: the delay from s to the reading is the same within CLOCK_JITTER for CLOCK_AGREE of the samples at one whole
//   MHz only. A request sent late (a busy computer) shows up as a sample that doesn't agree
//   (not with a clock that steps by more than CLOCK_GRAIN)
// grain (ms): the step of this computer's clock. Firefox makes it coarse when set to resist fingerprinting
const CLOCK_SPAN = 300, CLOCK_SAMPLES = 8, CLOCK_JITTER = 1.5, CLOCK_AGREE = 0.75, CLOCK_SLACK = 0.001, CLOCK_GRAIN = 1, CLOCK_MAX = 400;
// ms: the measurement gives up (plus perGrain times the clock's step, when that is over CLOCK_GRAIN); between samples
export const clockLimits = { most: 10000, perGrain: 300, pause: 30 };
// The step of now() (performance.now), CLOCK_GRAIN at least: the longest of three, twice that for a coarse clock, whose
// steps may also come at irregular times
export function clockGrain(now = () => performance.now()) {
	let most = 0;
	for (let k = 0, last = now(); k < 3; k++) {
		let t = now();
		while (t === last) t = now();
		if (k) most = Math.max(most, t - last);	// the first one began before this
		last = t;
	}
	return most > CLOCK_GRAIN ? 2 * most : CLOCK_GRAIN;
}
export function clockMhz(at, grain = CLOCK_GRAIN) {
	const n = at.length;
	if (n < CLOCK_SAMPLES || at[n - 1].s - at[0].s < CLOCK_SPAN) return null;
	const ticks = at.map((x) => ((at[0].v - x.v) >>> 0) / 1000);	// ms at 1 MHz
	let lo = 1, hi = CLOCK_MAX;
	for (let j = 1; j < n; j++) for (let i = 0; i < j; i++) {
		const d = ticks[j] - ticks[i];
		const most = at[j].r - at[i].s + grain, least = at[j].s - at[i].r - grain;
		lo = Math.max(lo, d / most);
		if (least > 0) hi = Math.min(hi, d / least);
	}
	const left = [];
	for (let m = Math.ceil(lo * (1 - CLOCK_SLACK)); m <= hi * (1 + CLOCK_SLACK); m++) left.push(m);
	if (left.length < 2 || grain > CLOCK_GRAIN) return left.length === 1 ? left[0] : null;
	const agree = left.filter((m) => {
		const late = at.map((x, i) => x.s - ticks[i] / m).sort((a, b) => a - b);
		const k = Math.ceil(n * CLOCK_AGREE) - 1;
		return late.some((x, i) => i + k < n && late[i + k] - x <= CLOCK_JITTER);
	});
	return agree.length === 1 ? agree[0] : null;
}
// The rx2 link's STUB frame (docs/spec/rx2-link.md 2): the second SoC's RadioFoundry starts its BL2
export const RX2_HELLO_REQ = 0x01, RX2_HELLO = 0x81, RX2_STUB = 0x05, RX2_STUB_MAGIC = 0x53545542;
export function rx2Frame(type, seq, payload) {
	const body = concat(new Uint8Array([payload.length, type, seq]), payload);
	const c = crc16(body);
	return concat(new Uint8Array([0xA5, 0x5A]), body, new Uint8Array([c >> 8, c & 0xFF]));
}
const ROM_HELLO = [0x02, 0x24, 0x00, 0x03], ROM_ACK = [0x02, 0x05, 0x00, 0x03], ROM_REPLY = [0x02, 0x14, 0x00, 0x03];
// The boot ROM's two other frames: it stops waiting (about 48 ms after its greeting when no answer came) and starts the
// firmware; and its NAK (BADSUM), which is also how it answers a repeated greeting reply once it took the first one
const ROM_NAK = [0x02, 0x0A, 0x00, 0x03];
// The ack, also with bit 7 set in any byte: a sender 5 % fast against its receiver (the GD-88's second SoC under a first
// stage from before divisor 20, docs/spec/rx2-link.md 4.2) has its last data bit read in the stop bit. The NAK and the
// ROM's other frames differ in the low 7 bits
const romAcked = (b, at) => b.length >= at + 4 && ROM_ACK.every((x, k) => (b[at + k] & 0x7F) === x);
// What the ROM sends when it stops waiting is the address it starts, little endian: 00 10 00 03 (0x03001000) on a
// radio with a loader at the start of its flash, 00 c0 00 03 (0x0300C000) on one whose flash names the application (a
// board with rom_entry). So a sign-off is any address in the program flash (0x03......) on a 256-byte boundary past
// the first; the ROM's own frames all start with 02 and never match
const signOffAt = (b, i) => b[i] === 0x00 && b[i + 3] === 0x03 && (b[i + 1] | b[i + 2]) !== 0;
export const romSignOffs = (b) => {
	let n = 0;
	for (let i = 0; i + 4 <= b.length; i++) n += signOffAt(b, i) ? 1 : 0;
	return n;
};
// The ROM said it stopped waiting. sent: the frame just written, which a cable that echoes sends back (the stub image
// holds such addresses, so the ones in an echo don't count)
const gaveUp = (b, sent = null) => romSignOffs(b) > (sent ? romSignOffs(sent) : 0);
// Before the greeting, switching the radio on puts stray bytes on the line: there a sign-off counts only as the last
// thing received, with the line quiet after it for this long (ms)
const SIGN_OFF_QUIET = 30;
// The boot ROM's greeting and sign-off seen through a cable that reads the line at another rate: a PL2303 adapter in a
// bad state keeps the rate it had before and ignores the page's (gotchas 16.6), so 02 24 00 03 comes in as 70 80 70 00 7c.
// Its shape still shows: two bursts of a few bytes, the second 25 to 300 ms after the first (the ROM's ~48 ms plus
// the USB's delays), then a quiet line, with no greeting in them. Bursts are bytes less than BURST_GAP ms apart; a
// group ends after GROUP_QUIET ms of quiet. Stray bytes from the power switch come one at a time
const BURST_GAP = 15, GROUP_QUIET = 300, GARBLED_MIN = 2, GARBLED_APART = [25, 300];
// Slow cable mode: the greeting reply goes out this often while the radio is switched on, and on for ROM_REPEAT_AFTER
// ms once the greeting is seen: the ROM drops what reaches it before its greeting, so only the answers sent after that
// count, and the ROM's 48 ms must be covered however late the greeting shows here (hardware-dm32.md 13.3)
export const ROM_REPEAT = 30, ROM_REPEAT_AFTER = 150;
// How long a wait for a quiet line lasts at most, in ms (Stub.drain)
// quiet: how long the line must be silent after a damaged frame before a read asks again, by the tries in a row that
// failed. A stream can stall for seconds and go on; bytes that come late would pass for the next answer
export const limits = { drain: 8000, quiet: [1500, 3000, 5000] };
// memory: SSI base, the GPIO chip select (the data flash's is PTA18), size. A radio's data memory is either the SPI NOR
// flash (q128) or an SPI NAND on the same bus and chip select (nand): the universal stub reads the NAND's 2 KB pages
// without their spare bytes, two to a 4 KB sector, when a read or checksum request carries NAND_FLAG and the stub was
// configured for a NAND board (stub/stubtool.py). It is only ever read.
export const MEM = {
	progmem: { base: SSI_PROG, cs: null, size: 0x100000, name: "program memory" },
	q128: { base: SSI_DATA, cs: 18, size: 0x1000000, name: "data memory" },
	nand: { base: SSI_DATA, cs: 18, size: 0x10000000, name: "NAND", nand: true },
};
const NAND_FLAG = 4;
// A write resolves when the bytes reach the computer's USB-serial driver, before the USB transfer: a margin for that
// queue. A cable's latency timer delays only what comes back from the radio, never a write
const NOREPLY_DRAIN_MS = 50;
// played when a run finishes: three green flashes, then the slow yellow blink resumes
export const DONE_LED = [[0, 255, 150], [0, 0, 150], [0, 255, 150], [0, 0, 150], [0, 255, 150], [0, 0, 150]];

const sum8 = (b) => b.reduce((a, x) => (a + x) & 0xFF, 0);
const be16 = (n) => new Uint8Array([(n >> 8) & 0xFF, n & 0xFF]);
const u32be = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const romCmd = (op, payload = new Uint8Array(0)) => concat(new Uint8Array([0x02, op, sum8(payload), 0x03]), payload);
const isBlank = (b) => b.every((x) => x === 0xFF);
const hexBytes = (b) => Array.from(b, (x) => x.toString(16).padStart(2, "0")).join(" ");
// the flags and chip select of a request; a sector read or checksum of the NAND also carries NAND_FLAG (a plain SPI
// transfer never does: the command bytes are the caller's)
const memArgs = (m, sectors = false) => new Uint8Array([1 | (m.cs !== null ? 2 : 0) | (sectors && m.nand ? NAND_FLAG : 0), m.cs || 0]);

function find(buf, pat) {
	outer: for (let i = 0; i + pat.length <= buf.length; i++) {
		for (let k = 0; k < pat.length; k++) if (buf[i + k] !== pat[k]) continue outer;
		return i;
	}
	return -1;
}

export const SRAM = [0x10000, 0x58000];	// the HR_C7000's main SRAM (hardware-dm32.md 2)

// The universal stub from data/c7000-stub.json: the image, its power-on load address, and the RAM it runs in
export function stubImages(json) {
	const image = Uint8Array.from(atob(json.univ.data), (c) => c.charCodeAt(0));
	return { image, sha: json.univ.sha256, load: json.univ.load, run: json.univ.run, end: json.univ.end };
}

// [run, end) from a universal stub's parameter block ('UCFG' at 0x80, layout 2 or later), or null
export function univLayout(image) {
	if (image.length < 0xC0 || String.fromCharCode(...image.subarray(0x80, 0x84)) !== "UCFG") return null;
	if ((image[0x84] | (image[0x85] << 8)) < 2) return null;
	return [u32le(image, 0xB8), u32le(image, 0xBC)];
}

// The boot ROM's flag at program flash 0 on a radio it starts directly, followed by the entry address (little endian)
export const ROM_FLAG = Uint8Array.of(0x74, 0x68, 0x64, 0x0C);	// "thd\x0c"
export const hasRomFlag = (sector) => sector.length >= 8 && ROM_FLAG.every((b, i) => sector[i] === b);

// The flag sector that names entry (stubtool.py write_rom_flag): the flag, the entry, then the rest of the current
// sector when it holds the flag already, else 0xFF
export function romFlagSector(cur, entry) {
	const out = hasRomFlag(cur) ? cur.slice(0, SECTOR) : new Uint8Array(SECTOR).fill(0xFF);
	out.set(ROM_FLAG, 0);
	out.set(le32(entry), 4);
	return out;
}

// The universal stub's own LED pins until CONFIG (PTB1 red, PTB0 green), and where its parameter block holds them
// (led_red, led_green: u32 little endian each)
export const DEFAULT_LED = { red: 33, green: 32 }, UCFG_LED = 0xA8;
// its UART before CONFIG, power latch and key (u32 each)
// (CABLE_UARTS: UART0 and UART1; the programming cable is on either, and the block holds it once CONFIG came in)
export const CABLE_UARTS = [0x14030000, 0x14040000];
export const UCFG_UART = 0x8C, UCFG_LATCH = 0x9C, UCFG_KEY = 0xA0;

// The universal stub with the board's LED pins in its parameter block (stubtool.py univ_for_board): the stub drives its
// LED pins from its first instruction, before CONFIG, and on some radios its own pins do something else. A SoC of a
// radio with two (board, its stub_board: pair) also gets the UART it listens on, its power latch and key. A copy; the
// image as it is without led or a parameter block
export function univForBoard(image, led, board = null) {
	if (!led || !univLayout(image)) return image;
	const out = image.slice();
	out.set(le32(led.red), UCFG_LED);
	out.set(le32(led.green), UCFG_LED + 4);
	if (board?.pair)
		for (const [off, v] of [[UCFG_UART, board.uart || 0], [UCFG_LATCH, board.latch], [UCFG_KEY, board.key]]) out.set(le32(v), off);
	return out;
}

// The checks stubtool's check_univ_load makes before the stub is sent: its run area inside SRAM, the image 4-byte
// aligned inside SRAM and inside the window the firmware offers, and no overlap between the loaded copy and the copy
// the entry code makes at the run address (the stub would stop at its entry instead)
export function univFits(image, load, window = null) {
	const lay = univLayout(image);
	if (!lay) throw new StubError("this does not look like the universal stub image");
	const [run, end] = lay, n = image.length, hex = (x) => "0x" + x.toString(16);
	if (!(SRAM[0] <= run && run + n <= end && end <= SRAM[1])) throw new StubError(`the stub's RAM ${hex(run)}-${hex(end)} is outside SRAM`);
	if (load % 4 || load < SRAM[0] || load + n > SRAM[1]) throw new StubError(`the stub can't be loaded at ${hex(load)}`);
	if (window && (load < window[0] || load + n > window[0] + window[1])) throw new StubError(`the stub does not fit the RAM the firmware offers at ${hex(window[0])}`);
	if (load !== run && load < run + n && run < load + n) throw new StubError(`loading the stub at ${hex(load)} overlaps its run address ${hex(run)}`);
	return lay;
}

export class Stub {
	// stream: link.js SerialStream or a simulated one (buf, write, clear, take)
	// reopen: opens the loader's port again after its device went away (reconnect), resolving the new stream
	constructor(stream, { log = () => {}, retries = 6, cable = "", reopen = null } = {}) {
		this.s = stream;
		this.reopen = reopen;
		this.reconnectMs = RECONNECT_MS;
		this.log = log;
		this.cable = cable;	// the programming cable's chip (adapter.js), named in a boot ROM error
		this.echo = false;	// the cable sends back what the page sends (seen in the boot ROM load)
		this.greetsOnce = true;	// a new boot ROM greeting is a restart (loadThroughRom)
		this.acksHigh = 0;	// boot ROM acks that came with bit 7 set (romAcked)
		this.retries = retries;
		this.retried = 0;
		this.info = null;
		this.size = {};		// per-radio memory sizes where they differ from MEM (the DB25-D's program flash is 2 MB)
		this.v6 = null;		// the universal stub's HELLO fields (protocol 6); null for an older stub
		this.sectorOp = false;	// protocol 7: whole-sector writes (op 0x0E); else one SPI request per step
		this.configured = null;	// the board profile the stub confirmed after CONFIG
		// the board's protected regions (c7000.boards[id].protect, board.toml [[flash.protect]]), from the profile
		// configure() gets: every erase and program checks them before it is sent
		this.protect = [];
		this.noise = null;	// {bytes, ms} once a wait for a quiet line gave up (drain)
		// the one "may be incomplete" fact (mayBeIncomplete): the radio read uncommitted at the start of this run
		// (committed), or an erase went out since. Never from a loader merely found running
		this.touched = false;
		this.runWrote = false;	// a run of this keepWriting erased or wrote (set before the first erase)
		this.linkChecked = false;	// checkLink passed in this session
		this.resetSent = false;	// the reset request went out (resetChip)
		// a board the boot ROM starts directly (board.toml [flash.stub] rom_entry, from configure's profile): committed()
		// also wants the flag sector at 0 to name this entry
		this.romEntry = null;
		this.flagPlan = null;	// {entry, sector}: the boot ROM flag sector an install planned, kept across its reruns
	}

	// ---- the link check before an install's first erase, and the way back to the loader after a stop

	// The payload of checkLink's frames to the radio: a WRITE's on a protocol 7 stub, else the longest the stub takes
	probeLen() {
		return this.sectorOp ? SECTOR + 10 : this.info?.maxPayload || CHUNK + 8;
	}

	// One op 09 request of `count` sectors of memory m from sa, streamed: yields each record {crc, method, data} (method 1
	// LZ4, 0 raw, 2 blank). A NAND ECC failure throws EccError (with ecc), any other
	// fault or status FrameError (a request whose header came damaged is refused too); the rest of the stream must then be drained. readSectors and linkBlocks read through it
	// (stubtool.py sectors)
	async *sectors(m, sa, count, compress, ecc = null) {
		this.s.clear();
		const payload = concat(be32(m.base), memArgs(m, true), be32(sa), new Uint8Array([count, compress ? 1 : 0]));
		await this.s.write(concat(new Uint8Array([0x02, 0x09, 0, payload.length, sum8(payload), 0x03]), payload));
		for (let i = 0; i < count; i++) {
			const [status, r] = await this.readFrame(i === 0 ? 3000 : 1500);
			if (status !== OK) {
				if (status === ECC && ecc) throw new EccError(`0x${(sa + i * SECTOR).toString(16)}: the NAND's ECC fails`);
				throw new FrameError(`stub op 0x09: status 0x${status.toString(16)}`);
			}
			if (r.length < 7 || r.length !== 7 + ((r[5] << 8) | r[6])) throw new FrameError("sector record malformed");
			yield { crc: u32be(r, 0), method: r[4], data: r.subarray(7) };
		}
	}

	// checkLink's read: `count` sectors of the bootloader area from LINK_READ_AT up (never erased, so full sectors on a
	// rerun too, where the application's start sector reads blank) streamed (op 09, uncompressed), each checked against
	// the radio's CRC (FrameError if one doesn't match). Resolves the bytes they took on the cable.
	async linkBlocks(count) {
		let moved = 0;
		for await (const { crc, method, data } of this.sectors(MEM.progmem, LINK_READ_AT, Math.min(count, (LINK_READ_END - LINK_READ_AT) / SECTOR), false)) {
			if (!unpack(crc, method, data)) throw new FrameError("a sector does not match the radio's CRC");
			moved += data.length + 13;
		}
		return moved;
	}

	// Before an install's first erase: full-size frames to the radio (op 0E with a flag no stub takes, refused with BADOP
	// once its checksum checked out: nothing is written) and streamed reads back, each checked by CRC. A damaged frame,
	// a CRC that doesn't match or more than LINK_CHECK_LOST lost replies throw CableError "unreliable", with the radio as
	// it was.
	async checkLink() {
		const t0 = Date.now(), n = this.probeLen();
		let moved = 0, rounds = 0, lost = 0;
		const ownUsb = isRadioUsb(this.s.port?.getInfo?.());	// a read that came short there is repeated like a lost reply
		const bad = async (why, damaged) => {
			this.retried++;
			if ((damaged && !ownUsb) || lost >= LINK_CHECK_LOST) {
				// the rest of a streamed read (3 s at 115200 baud), or it hides the next replies; the fault found is reported
				try { await this.drain(300); } catch (e) { /* gone */ }
				const text = `the cable or USB link to the radio is unreliable (${why}, after ${moved >> 10} KB)`;
				if (this.mayBeIncomplete()) throw new StubError(text);	// keepWriting says what that means: never "nothing was erased"
				throw new CableError(ownUsb ? "unreliable_usb" : "unreliable", `${text}: nothing was erased or written`);
			}
			lost++;
			this.log(`link check: ${why}, once more`);
			await this.drain(300);
		};
		while (!rounds || ((rounds < LINK_CHECK_ROUNDS || moved < LINK_CHECK_BYTES) && Date.now() - t0 < LINK_CHECK_MS)) {
			rounds++;
			for (let i = 0; i < 4; i++) {
				const junk = new Uint8Array(n - 10);
				crypto.getRandomValues(junk);
				try {
					await this.request(0x0E, concat(new Uint8Array(4), new Uint8Array([0x80, 0]), new Uint8Array(4), junk), { retries: 0, timeout: 2000 });
					throw new StubError(`the loader took the link check's frame${this.mayBeIncomplete() ? "" : ": nothing was erased or written"}`);
				} catch (e) {
					if (e.status === BADOP) moved += n + 12;
					else if (e.status !== undefined || !(e instanceof StubError) || e.message.startsWith("the loader took")) throw e;
					else await bad(e.message.replace(/^.*\((.*)\)$/, "$1"), !e.message.includes("no or malformed reply header"));
				}
			}
			try {
				moved += await this.linkBlocks(8);
			} catch (e) {
				if (!(e instanceof FrameError)) throw e;
				await bad(e.message, !e.message.includes("no or malformed"));
			}
		}
		this.log(`link check: ${moved >> 10} KB both ways in ${((Date.now() - t0) / 1000).toFixed(1)} s, ${lost ? "one frame sent again" : "every frame intact"}`);
	}

	// After an install stopped mid-write: the loader still runs from RAM. Let it finish what it was doing, drop what came
	// late and get a HELLO back, for up to RECONNECT_MS with growing pauses (stubtool.py reconnect). A port that closed
	// (a USB serial adapter enumerated again), or that takes no more writes after a stalled one (link.js fault), is
	// opened again through `reopen`, which may give another cable of the same kind: one where this radio's loader doesn't
	// answer is closed, and the next try opens again
	async reconnect() {
		await sleep(300);
		const end = Date.now() + this.reconnectMs;
		let pause = 300;
		for (;;) {
			let opened = false;
			try {
				if ((this.s.lost || this.s.closed || this.s.fault) && this.reopen) {
					try { await this.s.close?.(); } catch (e) { /* gone */ }
					this.s = await this.reopen();
					opened = true;
					this.log("the loader's port is open again");
				}
				await this.drain(300);
				await this.hello({ retries: 1 });
				if (this.configured && this.v6 && this.v6.board !== this.configured.id) throw new StubError("the loader on this port serves another radio");
				return;
			} catch (e) {
				if (opened) this.s.lost = true;	// not this radio's: closed, and the next port opened, on the next try
				if (Date.now() + pause > end) {
					if (opened) try { await this.s.close?.(); } catch (err) { /* gone */ }
					throw e;
				}
				await sleep(pause);
				pause = Math.min(pause * 2, 2000);
			}
		}
	}

	// What stood where a header was wanted: a dead line and a damaged frame need different fixes
	came(hdr) {
		return hdr.length ? `${hdr.length + this.s.buf.length} bytes came: ${Array.from(hdr, (b) => b.toString(16).padStart(2, "0")).join(" ")}` : "nothing came";
	}

	async readExact(n, timeout) {
		const until = Date.now() + timeout;
		while (this.s.buf.length < n && Date.now() < until) await moreData(this.s);
		return this.s.take(Math.min(n, this.s.buf.length));
	}

	// n bytes, waiting only as long as no more than gap ms pass between two arrivals, and never longer than a reply of n
	// bytes can take
	async readSteady(n, gap) {
		const until = Date.now() + 500 + n * 0.5;
		for (let had = this.s.buf.length, since = Date.now(); this.s.buf.length < n && Date.now() - since < gap && Date.now() < until;) {
			await moreData(this.s);
			if (this.s.buf.length !== had) {
				had = this.s.buf.length;
				since = Date.now();
			}
		}
		return this.s.take(Math.min(n, this.s.buf.length));
	}

	// ---- boot ROM

	// Resolves once the boot ROM greets the host (the radio was just switched on, or soft-reset). signal stops it.
	//
	// The ROM waits only about 48 ms for the answer, and a slow cable or USB hub can take longer than that to carry the
	// greeting in and the answer out. repeat (ms, slow cable mode): send the answer that often all along, so one is on
	// its way when the greeting goes out; only with the radio off at the start, since the firmware of a radio left on
	// would get it too. Resolves {answered}: true when the ROM took one of those (a NAK of a later one shows it, or the
	// greeting and ROM_REPEAT_AFTER ms of answers after it without the ROM giving up).
	//
	// The ROM giving up ends the wait with a code: rom-deaf when its greeting was seen and answers were on their way
	// (nothing the cable sends reaches the radio: no slower sending helps), rom-booted otherwise. rom-garbled: the
	// ROM's two frames came in a shape that can only be them, but not as their bytes (the cable reads the line wrong).
	// greeted (with repeat): the greeting came during a load (a rom-restarted error): the bytes after it are kept, and a
	// ROM that gives up doesn't end the wait (never rom-deaf) before restartsUntil (a Date.now() time), then rom-restarts
	async waitForRom(timeout, { signal, repeat = 0, greeted = false, restartsUntil = Infinity } = {}) {
		const until = Date.now() + timeout;
		if (!greeted) this.s.clear();
		// the answers go out in the background: a write that fails (the cable pulled) ends the wait with its error, and
		// is never left as an unhandled rejection
		let sending = Promise.resolve(), next = 0, heard = greeted && repeat ? Date.now() : 0, failed = null, tail = null;
		let had = 0, bursts = [], seen = [];
		try {
			while (Date.now() < until) {
				if (signal?.aborted) throw new StubError("stopped");
				if (repeat && Date.now() >= next) {
					next = Date.now() + repeat;
					sending = sending.then(() => this.s.write(new Uint8Array(ROM_REPLY))).catch((e) => { failed ||= e; });
				}
				if (failed) throw failed;
				const b = this.s.buf;
				const now = Date.now();
				if (b.length > had) {
					const last = bursts[bursts.length - 1];
					if (last && now - last.end < BURST_GAP) { last.n += b.length - had; last.end = now; }
					else bursts.push({ at: now, end: now, n: b.length - had });
					seen.push(...b.subarray(had));
				}
				had = b.length;
				if (!heard && bursts.length && now - bursts[bursts.length - 1].end >= GROUP_QUIET) {
					const [one, two] = bursts;
					if (bursts.length === 2 && one.n >= GARBLED_MIN && two.n >= GARBLED_MIN
						&& two.at - one.at >= GARBLED_APART[0] && two.at - one.at <= GARBLED_APART[1]) {
						this.log(`two frames that are not the boot ROM's greeting: ${hexBytes(Uint8Array.from(seen.slice(0, 16)))}`);
						this.s.take(b.length);
						throw new StubError("the radio's boot ROM greeted, but the bytes came through the cable wrong: "
							+ "the cable reads the radio's line at the wrong rate or badly", "rom-garbled");
					}
					bursts = [];
					seen = [];
				}
				const at = find(b, ROM_HELLO);
				if (at >= 0) {
					this.s.take(at + ROM_HELLO.length);
					if (!repeat) return { answered: false };
					heard = Date.now();
					continue;
				}
				if (repeat && (find(b, ROM_NAK) >= 0 || (heard && !gaveUp(b) && Date.now() - heard >= ROM_REPEAT_AFTER))) {
					this.s.take(b.length);
					return { answered: true };
				}
				if (heard && gaveUp(b)) {
					this.log(`after the boot ROM greeting: ${hexBytes(b.subarray(0, 16))}`);
					this.s.take(b.length);
					// it took an answer before it restarted, so the cable carries them: the next greeting may go better
					if (greeted) {
						if (Date.now() >= restartsUntil) throw new StubError("the radio restarted every time before it took the loader", "rom-restarts");
						heard = had = 0;
						bursts = [];
						seen = [];
						continue;
					}
					throw new StubError("the radio's boot ROM greeted, but none of the answers sent ahead reached it and it started the firmware: "
						+ "the radio does not receive what the cable sends", "rom-deaf");
				}
				if (b.length >= 4 && signOffAt(b, b.length - 4)) {
					if (tail?.n !== b.length) tail = { n: b.length, at: Date.now() };
					else if (Date.now() - tail.at >= SIGN_OFF_QUIET) {
						this.s.take(b.length);
						throw new StubError(repeat ? "the radio started its firmware without taking the loader, even with the answer sent ahead"
							: "the radio started its firmware: its boot ROM's greeting did not come through", "rom-booted");
					}
				} else {
					tail = null;
				}
				if (b.length > 64 && !tail) this.s.take(b.length - 3);
				had = this.s.buf.length;
				await sleep(1);
			}
		} finally {
			await sending;
		}
		throw new StubError("the radio's boot ROM did not answer");
	}

	// The boot ROM's acknowledgement of `sent`, within timeout. A cable that echoes (some USB-serial cables loop TX back
	// to RX) puts an exact copy of the frame first: it is dropped and the reading goes on. Other bytes ahead of the ack
	// (a damaged echo, seen on a CH340 cable) are passed over: the ack is the last thing the ROM sends, so it counts
	// when the bytes end with it. A NAK or the ROM giving up ends the wait, and so does a new greeting, once one can only
	// mean that the ROM started again (greetsOnce). {ok, got, late, restarted}: got is what came instead, for the log
	// and the error; late: the ROM gave up
	async romAck(sent, timeout) {
		const hello = this.greetsOnce && find(sent, ROM_HELLO) < 0;
		const until = Date.now() + timeout;
		for (;;) {
			const b = this.s.buf;
			const n = Math.min(b.length, sent.length);
			let echo = n > 0;
			for (let k = 0; k < n && echo; k++) echo = b[k] === sent[k];
			if (echo && b.length >= sent.length && !romAcked(b, 0)) {
				this.s.take(sent.length);
				if (!this.echo) this.log("the cable echoes what the page sends; the echo is ignored");
				this.echo = true;
				continue;
			}
			const ends = (pat) => b.length >= 4 && pat.every((x, k) => b[b.length - 4 + k] === x);
			if (romAcked(b, b.length - 4) && !(echo && b.length < sent.length)) {
				if (b.length > 4) this.log(`before the boot ROM's acknowledgement: ${hexBytes(b.subarray(0, Math.min(16, b.length - 4)))}`);
				const ack = b.subarray(b.length - 4);
				if (!ROM_ACK.every((x, k) => ack[k] === x)) {
					if (!this.acksHigh) this.log(`the acknowledgement came as ${hexBytes(ack)}: the other side's UART runs fast; taken as the ack`);
					this.acksHigh++;
				}
				this.s.take(b.length);
				return { ok: true, got: null };
			}
			const at = hello && !echo ? find(b, ROM_HELLO) : -1;
			if (at >= 0) return { ok: false, restarted: true, got: this.s.take(at + ROM_HELLO.length) };
			if (!echo && gaveUp(b, sent)) return { ok: false, late: true, got: this.s.take(Math.min(16, b.length)) };
			if (!echo && ends(ROM_NAK)) return { ok: false, got: this.s.take(Math.min(16, b.length)) };
			if (Date.now() >= until) return { ok: false, got: this.s.take(Math.min(16, b.length)) };
			await sleep(1);
		}
	}

	// A second SoC's BL2 that took the page's answer in an earlier try, and whose load then broke off, waits for blocks
	// and greets no more. Whether one does: block 0 of the loader is acknowledged. A block only goes to RAM
	async tookAnswer(image, load) {
		const frame = romCmd(0x18, concat(be32(load), new Uint8Array([0, 0, 0, 0x40]), image.subarray(0, ROM_BLOCK)));
		for (let i = 0; i < 2; i++) {
			this.s.clear();
			await this.s.write(frame);
			if ((await this.romAck(frame, 500)).ok) return true;
		}
		return false;
	}

	// After passTo({ask}): whether RadioFoundry runs on the second SoC, which answers HELLO_REQ with HELLO
	// (docs/spec/rx2-link.md 2): true, null when a BL2 greets instead, or false. Silence says nothing about it
	async secondRuns(ms) {
		for (let k = 0; k < 2; k++) {
			await this.s.write(rx2Frame(RX2_HELLO_REQ, 0, new Uint8Array(0)));
			let got = [];
			for (const until = Date.now() + ms / 2; Date.now() < until;) {
				got = got.concat([...await this.readExact(1, 20)]);
				if (find(new Uint8Array(got), ROM_HELLO) >= 0) return null;
				for (let i = 0; i + 7 <= got.length; i++) {
					const end = i + 7 + got[i + 2];
					if (got[i] !== 0xA5 || got[i + 1] !== 0x5A || got[i + 3] !== RX2_HELLO || got.length < end) continue;
					if (rx2Frame(RX2_HELLO, got[i + 4], new Uint8Array(got.slice(i + 5, end - 2))).every((b, j) => b === got[i + j])) return true;
				}
			}
		}
		return false;
	}

	// The UART this loader listens on, from the settings block in its RAM: which of a radio's two SoCs it runs on
	// (univForBoard names the second one's). 0: any of them; null: an older loader, or a block that can't be read
	async listensOn() {
		if (!this.v6) return null;
		const b = await this.peek(this.v6.run + 0x80, UCFG_UART - 0x80 + 4);
		return String.fromCharCode(...b.subarray(0, 4)) === "UCFG" ? u32le(b, UCFG_UART - 0x80) : null;
	}

	// What failed in the boot ROM load, with the bytes received, the cable and the ways out (the page offers the radio's
	// factory update mode next to Try Again: c7000ui.js factoryWay)
	romError(what, got) {
		const bytes = got?.length ? `received ${hexBytes(got)}` : "nothing received";
		const cable = this.cable ? `the ${this.cable} programming cable` : "the programming cable";
		// never the chip the user already has: an FTDI cable that failed is told to try a CP210x or PL2303 one
		const others = GOOD_CHIPS.filter((x) => x !== this.cable);
		const chips = `${others.slice(0, -1).join(", ")} or ${others[others.length - 1]}`;
		return new StubError(`${what} (${bytes}${this.echo ? "; the cable echoes" : ""}). The radio's boot ROM did not take the loader over ${cable}. `
			+ `Check that the plug is all the way in, try a cable with one of these chips: ${chips}, `
			+ (this.repeated ? "or install through the radio's factory update mode instead, which needs no load over the cable" : "or try the slow cable mode"));
	}

	// The ROM said it stopped waiting (its sign-off) before the answer to its greeting reached it
	romLate(got) {
		return new StubError(`the radio's boot ROM stopped waiting before the page's answer reached it (received ${hexBytes(got.subarray(0, 16))}). `
			+ (this.repeated ? "It did so even with the answer sent ahead" : "The cable or a USB hub carries it too slowly: try the slow cable mode"), "rom-late");
	}

	// The ROM greeted again during the load: the radio restarted. The bytes after the greeting stay in the buffer, for
	// a waitForRom({ greeted }) that answers it
	romRestarted(got) {
		this.log(`the boot ROM greeted again during the load (received ${hexBytes(got.subarray(Math.max(0, got.length - 16)))}): the radio restarted`);
		return new StubError("the radio restarted while the loader was being sent", "rom-restarted");
	}

	// Answer the ROM's greeting at once (it waits only about 48 ms), load the stub at `load` and start it. answered:
	// waitForRom's slow cable mode answered already. The ROM has no timeout once it took the answer (hardware-dm32.md 13.3)
	async loadThroughRom(image, load, progress = () => {}, { answered = false } = {}) {
		univFits(image, load);
		this.repeated = answered;
		// Whether a new greeting means a restart. Not before the first acknowledgement when the page has only just answered:
		// a second chip's BL2 greets about every 50 ms until the answer reaches it (docs/spec/rx2-link.md 4), and over a
		// slow cable more greetings are on their way by then
		this.greetsOnce = answered;
		const hello = new Uint8Array(ROM_REPLY);
		if (!answered) await this.s.write(hello);
		// the ROM's reply to it isn't needed; an echo of it shows the cable loops back. After slow cable mode the NAKs of
		// the answers still on their way come in too: they must be gone before block 0, so the page waits until the line
		// is quiet (the ROM has no timeout once it took the answer)
		await sleep(50);
		let reply = this.s.take(this.s.buf.length);
		for (let quiet = 0, until = Date.now() + 1500; answered && quiet < 100 && Date.now() < until; quiet += 10) {
			await sleep(10);
			if (this.s.buf.length) {
				reply = concat(reply, this.s.take(this.s.buf.length));
				quiet = -10;
			}
		}
		const again = this.greetsOnce ? find(reply, ROM_HELLO) : -1;
		if (again >= 0) {
			this.s.buf = concat(reply.subarray(again + ROM_HELLO.length), this.s.buf);
			throw this.romRestarted(reply.subarray(0, again + ROM_HELLO.length));
		}
		if (gaveUp(reply)) {
			this.log(`after the boot ROM greeting: ${hexBytes(reply.subarray(0, 16))}`);
			throw this.romLate(reply);
		}
		if (find(reply, hello) >= 0) {
			this.echo = true;
			this.log("the cable echoes what the page sends; the echo is ignored");
		}
		if (reply.length) this.log(`after the boot ROM greeting: ${hexBytes(reply.subarray(0, 16))}`);
		const padded = new Uint8Array(Math.ceil(image.length / ROM_BLOCK) * ROM_BLOCK).fill(0xFF);
		padded.set(image);
		const blocks = padded.length / ROM_BLOCK;
		this.log(`boot ROM answered; loading the ${padded.length}-byte stub (${blocks} blocks)`);
		for (let i = 0; i < blocks; i++) {
			const payload = concat(be32(load + i * ROM_BLOCK), new Uint8Array([0, 0, 0, 0x40]), padded.subarray(i * ROM_BLOCK, (i + 1) * ROM_BLOCK));
			let ok = false, got = null;
			for (let attempt = 0; attempt < 3 && !ok; attempt++) {	// a write to a fixed address: sending it again is safe
				this.s.clear();
				const frame = romCmd(0x18, payload);
				await this.s.write(frame);
				const r = await this.romAck(frame, 1000);
				ok = r.ok;
				got = r.got;
				if (!ok && r.restarted) throw this.romRestarted(got);
				if (!ok && r.late) throw this.romLate(got);
				if (!ok) this.log(`stub block ${i} not acknowledged (${got?.length ? `received ${hexBytes(got)}` : "nothing received"}), sending it again`);
			}
			if (!ok) throw this.romError(`stub block ${i} was not acknowledged`, got);
			this.greetsOnce = true;
			progress(i + 1, blocks);
		}
		this.s.clear();
		const go = romCmd(0x1B, be32(load));
		await this.s.write(go);
		const r = await this.romAck(go, 1000);
		if (r.restarted) throw this.romRestarted(r.got);
		if (!r.ok) {
			this.log(`start command not acknowledged (${r.got?.length ? `received ${hexBytes(r.got)}` : "nothing received"})`);
			throw this.romError("the start command was not acknowledged", r.got);
		}
		await this.helloWithin(3000, "the stub was started but does not answer");
	}

	// ---- entry from RadioFoundry (debug link STUB, docs/spec/debuglink.md 3.18)

	// {load, size, chunk} when the running RadioFoundry offers stub entry, null when it doesn't (built without
	// CONFIG_STUB_ENTRY: it refuses the command). strict: no answer throws instead of giving null. A port that went
	// away (the radio switched off or into update mode since it was connected) once read as "built without" on a
	// build that had stub entry
	static async rfoundryOffer(link, { strict = false } = {}) {
		let r;
		try {
			r = await link.request(DL_STUB, new Uint8Array([0]));
		} catch (e) {
			if (!strict || (e instanceof LinkError && /status/.test(e.message))) return null;
			throw new StubError(`RadioFoundry does not answer on this port (${e.message}): check that the radio is on and running RadioFoundry, then connect again`);
		}
		if (r.length < 14 || u32le(r, 0) !== STUB_MAGIC) return null;
		return { load: u32le(r, 4), size: u32le(r, 8), chunk: Math.min(r[12] | (r[13] << 8), 59) };
	}

	// End the first SoC's pass-through (passTo): the exit sequence in a write of its own between two quiet spells
	async bridgeExit() {
		await sleep(BRIDGE_QUIET_MS);
		await this.s.write(new Uint8Array(BRIDGE_EXIT));
		await sleep(BRIDGE_QUIET_MS);
	}

	// The second SoC through this stub, running on the first (docs/spec/rx2-link.md 4.2): the first SoC's UART to it gets
	// its pins (bridge.mux: address, bits to set), the stub passes the cable through (PASS), and the rx2 STUB frame sends
	// the second SoC's RadioFoundry to its BL2, which then offers the boot ROM's handshake (waitForRom). A
	// second SoC still in a stub from an earlier run is silent instead. Throws when the stub has no PASS. ask: the pass
	// alone, so a second SoC that runs its firmware goes on with it
	async passTo(bridge, { ask = false } = {}) {
		const [addr, bits] = bridge.mux;
		// measured for every pass, never kept from the last one: a try after a wrong rate must not repeat it
		const hz = this.s.setBaud ? await this.timerHz() : 0;
		if (hz && this.uartHz && hz !== this.uartHz) {
			this.log(`the loader's clock is ${hz / 1e6} MHz, not ${this.uartHz / 1e6}: configuring it again`);
			await this.sendConfig(this.configured, this.led, hz);
		}
		const v = u32le(await this.peek(addr, 4), 0);
		if (((v & bits) >>> 0) !== bits) await this.poke(addr, le32((v | bits) >>> 0));
		this.passing = true;	// a lost reply may still have started it: passExit ends it
		try {
			// no retry: once the stub passes, a second request would reach the other SoC
			await this.request(OP_PASS, concat(be32(bridge.uart), be32(PASS_IDLE_MS), be32(PASS_GUARD_MS)), { retries: 0 });
		} catch (e) {
			if (e.status) this.passing = false;
			throw e.status ? new StubError("the loader on the radio's main chip is older and cannot reach the second one: reload the page") : e;
		}
		this.log("the loader passes the cable to the second chip");
		await this.passRate(hz);
		if (!ask) await this.s.write(rx2Frame(RX2_STUB, 0, le32(RX2_STUB_MAGIC)));
	}

	// The cable at the UARTs' rate while the first SoC's stub passes (docs/spec/rx2-link.md 4.2 step 3): hz, the stub's
	// clock (0: measured here, through whichever stub answers). The home rate stays on the stream, so whichever Stub ends
	// the pass (passExit) puts it back
	async passRate(hz = 0) {
		if (!this.s.setBaud || this.s.passHome) return;
		const home = this.s.baud || 115200;
		const rate = wholeRate(hz || await this.timerHz(), home);
		this.s.pace = Math.floor((rate || home) * PASS_PACE);
		if (rate && Math.abs(rate - home) > home * PASS_RATE_SLACK) {
			await this.s.setBaud(rate);
			this.s.passHome = home;
			this.log(`the cable runs at ${rate} baud while it passes`);
		}
	}

	// Give the cable back to the first SoC's stub (passTo): the exit sequence alone, then its 05 + 1 and a HELLO. The
	// profile it was configured with stays (configured is the caller's to restore). True when it answered.
	// The pass never ends by itself, and the sequence or its reply can be lost on the cable: after a silent try the first
	// SoC's stub is asked for, by HELLO and the UART it listens on (the second SoC's stub may answer too), then the
	// sequence goes out again. wait: how long the first try listens for the 05
	async passExit({ wait = 1500 } = {}) {
		this.passing = false;
		this.s.pace = 0;
		const want = [0x02, OK, 0x00, 0x01, 0x01, 0x03, 0x01];
		for (let k = 0; k < PASS_EXIT_TRIES; k++) {
			await this.bridgeExit();
			if (this.s.passHome) {	// the first SoC's stub at home takes the cable's own rate, as before PASS
				const home = this.s.passHome;
				this.s.passHome = null;
				await this.s.setBaud(home);
			}
			const until = Date.now() + (k ? Math.min(wait, 500) : wait);
			let buf = [];
			while (Date.now() < until) {
				const b = await this.readExact(1, 50);
				if (!b.length) continue;
				buf = buf.concat([...b]).slice(-want.length);
				if (buf.length === want.length && buf.every((x, i) => x === want[i])) {
					await this.hello({ retries: 2 });
					return true;
				}
			}
			try {
				await this.hello();
				if ([0, null, ...CABLE_UARTS].includes(await this.listensOn())) return true;
			} catch (e) { /* nothing answers: the sequence again */ }
		}
		return false;
	}

	// The second SoC's state, from RadioFoundry on the first: RX2_F flags, or null when it doesn't say
	static async secondState(link) {
		try {
			return (await link.request(DL_RX2, new Uint8Array([0])))[0];
		} catch (e) {
			return null;
		}
	}

	// entry: where RadioFoundry jumps (the offered load address unless the stub runs elsewhere, as the STM32F4 one does)
	async enterFromRFoundry(image, progress = () => {}, { entry = null, restarted = false } = {}) {
		const link = new Link(this.s);
		const dl = async (payload, what) => {
			let last;
			for (let i = 0; i < 4; i++) {	// every request names its own offset or state: a resend is safe
				try {
					return await link.request(DL_STUB, payload);
				} catch (e) {
					last = e;
					if (!(e instanceof LinkError) || /status/.test(e.message)) break;
				}
			}
			throw new StubError(`RadioFoundry refused ${what} (${last?.message})`);
		};
		const offer = await Stub.rfoundryOffer(link, { strict: true });
		if (!offer) throw new StubError("this RadioFoundry build cannot hand over to the loader (built without CONFIG_STUB_ENTRY)");
		if (image.length > offer.size) {
			if (!restarted && (await this.restartToLoader(link))) return this.enterFromRFoundry(image, progress, { entry, restarted: true });
			throw new StubError(`the stub (${image.length} bytes) does not fit RadioFoundry's free RAM (${offer.size} bytes)`);
		}
		if (entry === null) univFits(image, offer.load, [offer.load, offer.size]);
		this.log(`RadioFoundry offers ${offer.size} bytes of RAM at 0x${offer.load.toString(16)}; sending the ${image.length}-byte stub`);
		await dl(concat(new Uint8Array([1]), le32(STUB_MAGIC), le32(image.length), le32(crc32(image)), le32(entry ?? offer.load)), "the stub transfer");
		for (let off = 0; off < image.length; off += offer.chunk) {
			await dl(concat(new Uint8Array([2]), le32(off), image.subarray(off, off + offer.chunk)), `the chunk at ${off}`);
			progress(Math.min(off + offer.chunk, image.length), image.length);
		}
		// Refused (7) with reason 1: the radio's watchdog runs and this loader doesn't feed it (an older copy of the site)
		await dl(concat(new Uint8Array([3]), le32(STUB_MAGIC)), "to start the loader (image incomplete or CRC mismatch; status 7: this firmware needs a newer loader, reload the page)");
		this.log("RadioFoundry is jumping to the stub");
		this.jumped = true;
		await this.afterJump();
	}

	// A build whose free RAM is too small for the stub: RadioFoundry restarts into its BL2's loader (debug link
	// REBOOT mode 2), which offers the stub the RAM the application used, and the stub goes in from there. False when the
	// radio refuses (a build without that loader) or the loader doesn't answer within reconnectMs
	async restartToLoader(link) {
		if (!this.reopen) return false;
		const chip = await link.chip().catch(() => null);
		if (!chip) return false;
		try {
			await link.request(CMD.REBOOT, concat(new Uint8Array([2]), le32(chip.token)));
		} catch (e) {
			if (e instanceof LinkError) return false;
			throw e;
		}
		this.log("RadioFoundry has too little free RAM for the stub: restarting into its BL2's loader");
		await sleep(1000);
		try { await this.s.close?.(); } catch (e) { /* gone */ }
		const end = Date.now() + this.reconnectMs;
		for (let pause = 300; Date.now() < end; pause = Math.min(pause * 2, 2000)) {
			await sleep(pause);
			try {
				this.s = await this.reopen();
				if (await Stub.rfoundryOffer(new Link(this.s))) return true;
				await this.s.close?.();
			} catch (e) { /* not back yet */ }
		}
		return false;
	}

	async afterJump() {
		await sleep(300);
		await this.drain(300);
		await this.helloWithin(3000, "RadioFoundry jumped to the stub but it does not answer: switch the radio off and on, then connect again");
	}

	// ---- stub frames: 02 op len(2) chk 03 payload -> 02 status len(2) chk 03 payload

	async request(op, payload = new Uint8Array(0), { retries = this.retries, timeout = 1000 } = {}) {
		const frame = concat(new Uint8Array([0x02, op, payload.length >> 8, payload.length & 0xFF, sum8(payload), 0x03]), payload);
		let why = "";
		let answered = 0;	// the status of the loader's last answer: it heard something, and still runs
		let late = false;	// a reply came damaged or in part: the rest may still come, and spoil the next answer
		let silent = false;	// a try had no answer in its time: that answer may still come, after the one asked again
		for (let attempt = 0; attempt <= retries; attempt++) {
			this.s.clear();
			await this.s.write(frame);
			const hdr = await this.readExact(6, timeout);
			if (hdr.length !== 6 || hdr[0] !== 0x02 || hdr[5] !== 0x03) {
				why = `no or malformed reply header, ${this.came(hdr)}`;
				late ||= hdr.length > 0;
				silent ||= hdr.length === 0;
			} else {
				const n = (hdr[2] << 8) | hdr[3];
				const body = await this.readExact(n, 500 + n * 0.2);
				answered = hdr[1];
				late ||= body.length !== n;
				if (body.length !== n) why = `reply short (${body.length} of ${n} bytes)`;
				else if (sum8(body) !== hdr[4]) why = "reply checksum";
				else if (hdr[1] === OK) {
					// a reply names no request: the one taken may be the late one, the other is still on its way
					if (silent) await this.drain(150, 1500);
					return body;
				}
				else if (hdr[1] === BADSUM) why = "the radio saw a bad request checksum";
				else if (hdr[1] === TOOLONG) {
					// no request here is too long: its length came damaged (no checksum covers the header). The loader answered at
					// the header, so the rest of the frame is still on its way
					why = "the radio saw a damaged request header";
					await sleep((frame.length * 10 * 1000) / (this.s.baud || 115200));
				} else if (hdr[1] === BADOP && attempt < retries) why = "the radio did not know the request";	// the op may have come damaged
				else throw Object.assign(new StubError(`stub op 0x${op.toString(16)} refused: status 0x${hdr[1].toString(16)}`), { status: hdr[1] });
			}
			this.retried++;
			if (attempt < retries) {
				this.log(`op 0x${op.toString(16)}: ${why}, again (${attempt + 1} of ${retries})`);
				await (late ? this.drain(150 * (attempt + 1), 1500) : sleep(20));
			}
		}
		throw Object.assign(new StubError(`op 0x${op.toString(16)}: no clean reply after ${retries + 1} tries (${why})`), { transport: true, answered });
	}

	// The write resolves once the bytes are handed to the cable's driver, not once they are on the line: wait out the
	// frame at the line rate and the driver's queue, or a port closed next (Restart Radio) discards it and the radio stays
	// in the stub
	async sendNoReply(op, payload) {
		this.s.clear();
		const frame = concat(new Uint8Array([0x02, op, payload.length >> 8, payload.length & 0xFF, sum8(payload), 0x03]), payload);
		await this.s.write(frame);
		await sleep(NOREPLY_DRAIN_MS + Math.ceil((frame.length * 10 * 1000) / (this.s.baud || 115200)));
	}

	async hello({ retries = 0 } = {}) {
		const r = await this.request(0x01, new Uint8Array(0), { retries });
		if (String.fromCharCode(...r.subarray(0, 6)) !== "C7STUB") throw new StubError("unexpected hello");
		this.info = { version: r[6], maxPayload: (r[7] << 8) | r[8] };
		this.sectorOp = r[6] >= WRITE_VERSION;
		const g = (o) => ((r[o] << 24) | (r[o + 1] << 16) | (r[o + 2] << 8) | r[o + 3]) >>> 0;
		this.v6 = r.length >= 43 && r[6] >= 6 ? { load: g(9), board: r[17], flags: r[18], run: g(19), image: g(23), bssEnd: g(27),
			stackLo: g(31), stackTop: g(35), stackUsed: g(39) } : null;
		return this.info;
	}

	// Send the board's profile to the universal stub (CONFIG, op 0x0D: clock, power latch and key pins, LEDs, board id,
	// flags, the UART this request came in on) and check the echo in the next HELLO. Writes wait for this. The clock is
	// the APB clock, measured (24 MHz under the boot ROM, 36 MHz on the DB25-D, 84 MHz under RadioFoundry on the DM-32UV and
	// DM-1801 Pro). An older stub has no CONFIG. The LED pins: the profile's, else the stub's own.
	async configure(profile, led = profile?.led || DEFAULT_LED) {
		if (profile?.protect) this.protect = profile.protect;
		if (profile && "rom_entry" in profile) this.romEntry = profile.rom_entry ?? null;
		if (!this.v6) return;
		if (this.v6.board && this.v6.board === profile.id && this.v6.flags === (profile.nand ? 1 : 0)) {
			this.configured = profile;
			return;
		}
		await this.sendConfig(profile, led, await this.timerHz());
	}

	async sendConfig(profile, led, hz) {
		await this.request(0x0D, concat(be32(hz), be32(hz), new Uint8Array([profile.latch, profile.key, led.red, led.green, profile.id,
			profile.nand ? 1 : 0, 3, 0])));
		await this.hello({ retries: this.retries });	// a request like any other here: a damaged reply is asked for again
		if (!this.v6 || this.v6.board !== profile.id || this.v6.flags !== (profile.nand ? 1 : 0))
			throw new StubError("the loader did not take the radio's configuration: nothing was written");
		this.configured = profile;
		this.uartHz = hz;
		this.led = led;
		this.log(`loader configured (board ${profile.id}, clock ${(hz / 1e6).toFixed(1)} MHz); runs at 0x${this.v6.run.toString(16)}-0x${this.v6.stackTop.toString(16)}, stack ${this.v6.stackUsed} of ${this.v6.stackTop - this.v6.stackLo} bytes used`);
	}

	async helloWithin(ms, message) {
		const until = Date.now() + ms;
		for (;;) {
			try {
				const i = await this.hello();
				this.log(`stub v${i.version} running (max payload ${i.maxPayload})`);
				return i;
			} catch (e) {
				if (Date.now() > until) throw new StubError(message);
			}
		}
	}

	// A stub left running by an earlier run (the radio still in loader mode)
	// retries: for a loader known to run, whose reply a poor link can lose like any other
	async attach({ retries = 0 } = {}) {
		await this.drain(300);
		try {
			return await this.hello({ retries });
		} catch (e) {
			return null;
		}
	}

	// Drop what the stub still streams until the line has been quiet for `quiet` ms: true once it is. The longest
	// thing a stub still sends is the rest of one read (WINDOW sectors, under 6 s at 115200 baud), so a line that is
	// not quiet after limits.drain carries data nothing asked for: a faulty cable or adapter, a plug half in, or a
	// device that talks by itself. The wait ends there (false) with what came in this.noise, where it once never ended
	async drain(quiet = 400, limit = limits.drain) {
		const t0 = Date.now();
		let bytes = 0;
		for (;;) {
			this.s.clear();
			await sleep(quiet);
			if (!this.s.buf.length) return true;
			bytes += this.s.buf.length;
			const ms = Date.now() - t0;
			if (ms >= limit) {
				this.noise = { bytes, ms };
				this.log(`the line never went quiet: ${bytes} bytes in ${(ms / 1000).toFixed(1)} s that nothing asked for`);
				return false;
			}
		}
	}

	peek(addr, n, opts) { return this.request(0x02, concat(be32(addr), be16(n)), opts); }
	poke(addr, data) { return this.request(0x03, concat(be32(addr), data)); }

	async spi(mem, tx, rxLen, opts = {}) {
		const m = MEM[mem];
		const r = await this.request(0x05, concat(be32(m.base), memArgs(m), be16(tx.length), be16(rxLen), tx), opts);
		if (r.length !== rxLen) throw new StubError(`SPI reply is ${r.length} bytes, wanted ${rxLen}`);
		return r;
	}

	// The JEDEC ID; refuses a chip that doesn't answer (chip select or cable wrong). An SPI NAND answers 0x9F after a
	// dummy byte, with its maker and device
	async checkId(mem) {
		const id = MEM[mem].nand ? await this.spi(mem, new Uint8Array([0x9F, 0x00]), 2) : await this.spi(mem, new Uint8Array([0x9F]), 3);
		const hexId = [...id].map((b) => b.toString(16).padStart(2, "0")).join("");
		if (/^(ff)+$|^(00)+$/.test(hexId)) throw new StubError(`the ${MEM[mem].name} chip does not answer (${hexId})`);
		return hexId;
	}

	// [{crc, blank}] for `count` sectors from addr, computed by the radio: no flash data crosses the cable
	async sums(mem, addr, count) {
		const m = MEM[mem];
		const r = await this.request(0x07, concat(be32(m.base), memArgs(m, true), be32(addr), be16(count)), { timeout: 1000 + count * 150 });
		if (r.length !== count * 5) throw new StubError(`sector sums reply is ${r.length} bytes, wanted ${count * 5}`);
		return Array.from({ length: count }, (_, i) => ({ crc: u32be(r, i * 5), blank: r[i * 5 + 4] === 1 }));
	}

	// Sector addresses in [start, start + data.length) where the flash differs from data, by CRC. ecc: a NAND's sectors
	// whose ECC fails (Stub.dump), which have no CRC of the radio's: a window holding one is summed sector by sector
	// without them, and a sector that fails its ECC only now counts as differing (read again, it joins them)
	async verify(mem, data, start = 0, progress = () => {}, { ecc = null } = {}) {
		if (start % SECTOR || data.length % SECTOR) throw new StubError("verify needs whole 4 KB sectors");
		const bad = [];
		const end = start + data.length;
		for (let w = start; w < end; w += WINDOW * SECTOR) {
			const count = Math.min(WINDOW, (end - w) / SECTOR);
			let sums;
			try {
				sums = await this.sums(mem, w, count);
			} catch (e) {
				if (!ecc || e.status !== ECC) throw e;
				sums = [];
				for (let a = w; a < w + count * SECTOR; a += SECTOR) {
					if (ecc.has(a)) sums.push(null);
					else sums.push(await this.sums(mem, a, 1).then((r) => r[0], (e1) => { if (e1.status !== ECC) throw e1; return { crc: -1 }; }));
				}
			}
			sums.forEach((sum, i) => {
				const off = w + i * SECTOR - start;
				if (sum && crc32(data.subarray(off, off + SECTOR)) !== sum.crc) bad.push(w + i * SECTOR);
			});
			progress(Math.min(w + WINDOW * SECTOR, end) - start, data.length);
		}
		return bad;
	}

	// gap: how long the reply may stand still once it has begun (ms); 0: by its length instead, for a slow cable
	async readFrame(timeout, { gap = 0 } = {}) {
		const hdr = await this.readExact(6, timeout);
		if (hdr.length !== 6 || hdr[0] !== 0x02 || hdr[5] !== 0x03) throw new FrameError(`no or malformed frame header, ${this.came(hdr)}`);
		const n = (hdr[2] << 8) | hdr[3];
		const body = gap ? await this.readSteady(n, gap) : await this.readExact(n, 500 + n * 0.2);
		if (body.length !== n) throw new FrameError(`frame short (${body.length} of ${n} bytes)`);
		if (sum8(body) !== hdr[4]) throw new FrameError("frame checksum");
		return [hdr[1], body];
	}

	// Read [start, end) of a memory. The radio sends each sector blank (a flag), LZ4-compressed or raw with its CRC-32;
	// a sector that doesn't match is asked for again, uncompressed from the second try. A record carries no address, so
	// one left over from a request cut short could pass for another sector: at the end every sector is checked against
	// the radio's own CRCs (op 07) and read again until it matches. A NAND sector whose ECC fails is taken as the chip
	// holds it (nandRaw), without a CRC to check it by; this.ecc lists them after the read. progress(done, total, stats)
	async dump(mem, start, end, { progress = () => {}, onRetry = () => {}, signal, compress = true } = {}) {
		const m = MEM[mem];
		const size = this.size[mem] || m.size;
		if (!(start >= 0 && start < end && end <= size)) throw new StubError(`${m.name} range must lie within 0..0x${size.toString(16)}`);
		await this.checkId(mem);
		const lo = Math.floor(start / SECTOR) * SECTOR, hi = Math.ceil(end / SECTOR) * SECTOR;
		const full = new Uint8Array(hi - lo);
		const stats = { blank: 0, packed: 0, wire: 0 };
		const ecc = m.nand ? new Set() : null;
		await this.readSectors(m, full, lo, lo, hi, { compress, signal, stats, ecc,
			progress: (sa) => progress(Math.min(sa, end) - start, end - start, stats), onRetry });
		for (let pass = 0; ; pass++) {
			const bad = await this.verify(mem, full, lo, () => {}, { ecc });
			if (!bad.length) break;
			if (pass >= this.retries) throw new StubError(`0x${bad[0].toString(16)}: the read does not match the radio's checksum after ${pass + 1} tries`);
			this.log(`${bad.length} sector(s) read wrong (first 0x${bad[0].toString(16)}), reading them again`);
			this.retried += bad.length;
			for (const sa of bad) await this.readSectors(m, full, lo, sa, sa + SECTOR, { compress: false, signal, stats, ecc, onRetry });
		}
		this.stats = stats;
		this.ecc = ecc ? [...ecc].sort((a, b) => a - b) : [];
		// a whole memory is returned as read: a NAND's copy would hold its size twice
		return start === lo && end === hi ? full : full.slice(start - lo, end - lo);
	}

	// Sectors [from, to) into full (which starts at base), resuming where a damaged frame stopped
	async readSectors(m, full, base, from, to, { compress, signal, stats, ecc = null, progress = () => {}, onRetry = () => {} }) {
		let sa = from, fails = 0, want = compress;
		while (sa < to) {
			if (signal?.aborted) throw new StubError("stopped");
			const count = fails ? 1 : Math.min(PACK, (to - sa) / SECTOR);	// one at a time after a damaged frame: less left over
			try {
				for await (const { crc, method, data } of this.sectors(m, sa, count, want, ecc)) {
					const sec = unpack(crc, method, data);
					if (!sec) throw new FrameError(`0x${sa.toString(16)}: sector does not match the radio's CRC`);
					stats.blank += method === 2;
					stats.packed += method === 1;
					stats.wire += data.length;
					full.set(sec, sa - base);
					sa += SECTOR;
					fails = 0;
					want = compress;
					progress(sa);
				}
			} catch (e) {
				if (e instanceof EccError) {
					// the frames before it came through; the stub sends nothing after its error
					full.set(await this.nandRaw(sa), sa - base);
					ecc.add(sa);
					this.log(`0x${sa.toString(16)}: the NAND's ECC can't correct this sector; kept as the chip holds it`);
					sa += SECTOR;
					fails = 0;
					want = compress;
					progress(sa);
					continue;
				}
				if (!(e instanceof FrameError)) throw e;
				fails++;
				this.retried++;
				if (fails > this.retries) throw new StubError(`0x${sa.toString(16)}: no clean read after ${fails} tries (${e.message})`);
				this.log(`0x${sa.toString(16)}: ${e.message}, resuming here (${fails} of ${this.retries})`);
				// the first retry is routine; from the second the user is told, and the next good sector clears it (progress)
				if (fails >= 2) onRetry(fails, this.retries, sa);
				await this.drain(limits.quiet[Math.min(fails, limits.quiet.length) - 1]);
				want = compress && fails < 2;
			}
		}
	}

	// The 4 KB at addr of the SPI NAND as the chip holds it, whatever its ECC says, by generic SPI requests: for each 2 KB
	// page a page read (0x13 and the page), the status feature (0x0F 0xC0) until it is not busy, then the cache (0x03, a
	// column, a dummy byte) in halves that fit a reply: the standard SPI NAND commands, as the stub's own NAND reads use
	// them. Read twice; both must be the same
	async nandRaw(addr) {
		const once = async () => {
			const out = new Uint8Array(SECTOR);
			for (let h = 0; h < SECTOR / NAND_PAGE; h++) {
				const pg = (addr + h * NAND_PAGE) / NAND_PAGE;
				await this.spi("nand", new Uint8Array([0x13, (pg >> 16) & 0xFF, (pg >> 8) & 0xFF, pg & 0xFF]), 0);
				for (let n = 0; (await this.spi("nand", new Uint8Array([0x0F, 0xC0]), 1))[0] & 1; n++)
					if (n >= 50) throw new StubError(`0x${addr.toString(16)}: the NAND stays busy after a page read`);
				for (let col = 0; col < NAND_PAGE; col += 1024)
					out.set(await this.spi("nand", new Uint8Array([0x03, col >> 8, col & 0xFF, 0]), 1024), h * NAND_PAGE + col);
			}
			return out;
		};
		for (let i = 0; i <= this.retries; i++) {
			const a = await once(), b = await once();
			if (a.every((x, k) => x === b[k])) return a;
		}
		throw new StubError(`0x${addr.toString(16)}: the NAND's ECC fails here and the page reads differently each time`);
	}

	// ---- writes (generic SPI flash ops: write enable 06, status 05, sector erase 20, page program 02)

	async status(mem) { return (await this.spi(mem, new Uint8Array([0x05]), 1))[0]; }

	async waitReady(mem, what, timeout) {
		const until = Date.now() + timeout;
		for (;;) {
			const st = await this.status(mem);
			if (!(st & 1)) return st;
			if (Date.now() > until) throw new StubError(`${what}: flash still busy after ${timeout / 1000} s`);
		}
	}

	// The last check before a flash command goes out, whoever built it (stubtool.py _guard): a sector erase or page
	// program must miss the protected regions, a chip erase is refused on a memory that has any
	guard(mem, tx) {
		const m = { progmem: "progmem", q128: "data" }[mem];
		const op = tx[0], a = (tx[1] << 16) | (tx[2] << 8) | tx[3];
		try {
			if (op === 0x60 || op === 0xC7) protect.checkWhole(this.protect, m);
			else if (op === 0x20 || op === 0x52 || op === 0xD8) {
				const n = { 0x20: SECTOR, 0x52: 0x8000, 0xD8: 0x10000 }[op];
				protect.check(this.protect, m, a - (a % n), a - (a % n) + n, "erase");
			} else if (op === 0x02) protect.check(this.protect, m, a, a + Math.max(tx.length - 4, 1), "program");
		} catch (e) {
			throw new StubError(e.message);
		}
	}

	async writeCmd(mem, tx, what, timeout) {
		if (MEM[mem].nand) throw new StubError("the NAND is only read here");
		this.guard(mem, tx);
		await this.spi(mem, new Uint8Array([0x06]), 0);
		const st = await this.status(mem);
		if (!(st & 2)) throw new StubError(`${what}: write enable did not stick (status 0x${st.toString(16)}): chip write-protected?`);
		await this.spi(mem, tx, 0);
		await this.waitReady(mem, what, timeout);
	}

	// The application's start sector (writeProgram erased it first): all but its first page, checked by CRC, then the
	// first page alone (page program 0x02, no erase). A stop before that last page leaves the first page blank, which
	// committed() reads as not committed, and a body that went in wrong never gets the first page over it. Resolves the
	// radio's CRC of the whole sector
	async writeStartSector(addr, data) {
		const rest = data.slice();
		rest.fill(0xFF, 0, PAGE);
		const body = (await this.writeSector(addr, rest)) ?? (await this.sums("progmem", addr, 1))[0].crc;
		if (body !== crc32(rest)) return body;	// the caller writes the sector again, its first page still blank
		const head = data.subarray(0, PAGE);
		if (!isBlank(head)) await this.writeCmd("progmem", concat(new Uint8Array([0x02, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF]), head), `program 0x${addr.toString(16)}`, 1000);
		return (await this.sums("progmem", addr, 1))[0].crc;
	}

	// Erase the program flash sector at addr and program data into it. A protocol 7 stub does all of it in one request
	// (op 0x0E) and answers with the CRC-32 it reads back; an older one takes write enable, status, command and busy
	// polls as separate SPI requests, four or more per page. Resolves the radio's CRC, or null when only a SUMS can tell
	async writeSector(addr, data) {
		if (this.sectorOp) {
			const m = MEM.progmem;
			const payload = concat(be32(m.base), memArgs(m), be32(addr), isBlank(data) ? new Uint8Array(0) : data);
			let r;
			try {	// the frame's time on the wire, then erase and program (worst case about 2 s)
				r = await this.request(0x0E, payload, { timeout: 4000 + Math.ceil((payload.length * 10 * 1000) / (this.s.baud || 115200)) });
			} catch (e) {
				if (e.status === NOWEL) throw new StubError(`write 0x${addr.toString(16)}: write enable did not stick: chip write-protected?`);
				if (e.status === SPITIMEOUT) throw new StubError(`write 0x${addr.toString(16)}: the flash stayed busy past its erase or program time`);
				throw e;
			}
			if (r.length !== 4) throw new StubError(`write 0x${addr.toString(16)}: reply is ${r.length} bytes, wanted 4`);
			return u32be(r, 0);
		}
		const a3 = (a) => new Uint8Array([(a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF]);
		await this.writeCmd("progmem", concat(new Uint8Array([0x20]), a3(addr)), `erase 0x${addr.toString(16)}`, 3000);
		for (let p = 0; p < SECTOR; p += PAGE) {
			const page = data.subarray(p, p + PAGE);
			if (!isBlank(page)) await this.writeCmd("progmem", concat(new Uint8Array([0x02]), a3(addr + p), page), `program 0x${(addr + p).toString(16)}`, 1000);
		}
		return null;
	}

	// Program `data` (whole sectors) into the program flash at `start`, which must lie in the application area
	// [appStart, appEnd). Only sectors whose CRC differs are written; each is read back by CRC at once and written
	// again (up to 3 times) when it doesn't match, the first sector of the application last, so the radio only has a
	// start address when everything else is in place. A final CRC pass over the whole range ends it.
	// A protected region of the board (this.protect) refuses the write before anything is erased; with carve (a
	// restore) its sectors are left as the radio has them instead ("kept") and the rest is written.
	// romFlag (a board the boot ROM starts directly): async () => the flag sector at 0 as it must be (romFlagSector, or a
	// restore's own). It goes in while the start sector is blank, which comes back last, so committed() covers both.
	// onSector(addr, state): "todo" | "same" | "kept" | "writing" | "retry" | "written"
	async writeProgram(data, start, { appStart, appEnd, onSector = () => {}, signal, carve = false, romFlag = null } = {}) {
		if (start % SECTOR || data.length % SECTOR || !data.length) throw refusal("writes are whole 4 KB sectors");
		if (start < appStart || start + data.length > appEnd) throw refusal(`refusing to write outside the application area 0x${appStart.toString(16)}..0x${appEnd.toString(16)}`);
		if (!carve) {
			try {
				protect.check(this.protect, "progmem", start, start + data.length);
			} catch (e) {
				throw refusal(e.message);
			}
		}
		const kept = (a) => protect.overlapping(this.protect, "progmem", a, a + SECTOR).length > 0;
		await this.readState(appStart);	// first, before any step that can fail: an earlier install that stopped
		if (this.v6 && !this.configured) throw refusal("the loader's radio configuration is not confirmed: refusing to write");
		await this.checkId("progmem");
		const todo = (await this.verify("progmem", data, start)).filter((a) => !kept(a));
		let flag = romFlag ? await romFlag() : null;
		if (flag && !(await this.verify("progmem", flag, 0)).length) flag = null;
		if (flag) {
			try {
				protect.check(this.protect, "progmem", 0, SECTOR);	// before the link check and any erase
			} catch (e) {
				throw refusal(e.message);
			}
		}
		// the application's start sector goes blank first and comes back last: until the end the radio has no start
		// address (committed() reads that from the flash) rather than an old one over half-new code, or a flag
		// naming an entry not yet written
		const startHere = appStart >= start && appStart < start + data.length && !kept(appStart);
		if ((todo.length || flag) && startHere && !todo.includes(appStart)) todo.unshift(appStart);
		if (romFlag) onSector(0, flag ? "todo" : "same");
		for (let a = start; a < start + data.length; a += SECTOR) onSector(a, kept(a) ? "kept" : todo.includes(a) ? "todo" : "same");
		// no start sector written here (a restore that keeps it): the flag goes last, and committed() wants it in
		const order = todo.filter((a) => a !== appStart).concat(todo.includes(appStart) ? [appStart] : flag ? [0] : []);
		if (order.length && !this.linkChecked) {
			await this.checkLink();	// nothing erased yet: a damaging link stops here
			this.linkChecked = true;
		}
		const blank = !todo.includes(appStart) || (await this.sums("progmem", appStart, 1))[0].blank;
		if (order.length) this.touched = this.runWrote = true;	// right before the first erase
		if (!blank) await this.writeSector(appStart, new Uint8Array(SECTOR).fill(0xFF));
		for (const a of order) {
			if (signal?.aborted) throw new StubError("stopped");
			if ((a === appStart || a === 0) && flag) {
				onSector(0, "writing");
				await this.writeRomFlag(null, { sector: flag });
				onSector(0, "written");
				if (a === 0) continue;
			}
			const sec = data.subarray(a - start, a - start + SECTOR);
			for (let attempt = 1; ; attempt++) {
				onSector(a, attempt === 1 ? "writing" : "retry");
				const crc = a === appStart ? await this.writeStartSector(a, sec) : (await this.writeSector(a, sec)) ?? (await this.sums("progmem", a, 1))[0].crc;
				if (crc === crc32(sec)) break;
				this.log(`0x${a.toString(16)}: read back differs, writing it again (${attempt} of 3)`);
				if (attempt === 3) throw new StubError(`0x${a.toString(16)}: the sector reads back wrong after 3 writes`);
			}
			onSector(a, "written");
		}
		const bad = todo.length ? (await this.verify("progmem", data, start)).filter((a) => !kept(a)) : [];
		if (bad.length) throw new StubError(`verify after write: sectors differ at ${bad.map((x) => "0x" + x.toString(16)).join(", ")}`);
		this.flagPlan = null;
		if (order.length) this.touched = false;	// the commit (and the flag) written and verified: complete again
		return { written: todo.length + (flag ? 1 : 0), same: data.length / SECTOR - todo.length };
	}

	// The one "may be incomplete" fact: the radio read uncommitted at the start of this run (readState), or an erase
	// went out since. Every message and every way out of the loader decides from this (stubtool.py may_be_incomplete)
	mayBeIncomplete() {
		return this.touched;
	}

	// Read from the radio before any step of a write that can fail. A read that fails leaves the fact as it was: only
	// an erase of ours makes a radio maybe incomplete
	async readState(appStart) {
		this.touched = !(await this.committed(appStart));
	}

	// The application's first page holds something: an install that stopped part way leaves it blank (writeProgram
	// erases the start sector first, writes it last and its first page last of all, writeStartSector), and so does a
	// radio whose application was erased. The HR_C7000 application has no vector table to check (its first bytes are
	// code), so the page written last is the mark. On a board the boot ROM starts directly (romEntry) sector 0 must hold
	// a flag naming some entry: the original firmware's counts too (a radio never installed, or restored). Only
	// writeProgram wants this entry, and checks the flag it wrote
	async committed(appStart) {
		// a plain SPI read, as stubtool.py's, so the id check can't stand between an install and this fact
		if (isBlank(await this.spi("progmem", new Uint8Array([0x03, (appStart >> 16) & 0xFF, (appStart >> 8) & 0xFF, appStart & 0xFF]), PAGE))) return false;
		if (this.romEntry === null) return true;
		const head = await this.spi("progmem", new Uint8Array([0x03, 0, 0, 0]), 8);
		return hasRomFlag(head) && u32le(head, 4) !== 0xFFFFFFFF;
	}

	// Leave the loader into the radio's firmware, only once the flash shows the application's start sector in place
	// (committed). A radio whose state can't be read is not restarted either: the read's error stands (fails closed)
	// The one way out of the loader (stubtool.py leave_loader): every restart goes through it
	async restartFirmware(appStart) {
		this.resetSent = false;
		// a read that fails here leaves the fact as it was: a verified install whose restart lost the link is complete
		if (!(await this.committed(appStart))) this.touched = true;
		if (this.mayBeIncomplete()) throw refusal("the radio has no complete firmware: an install stopped part way, so the radio was not restarted");
		await this.resetChip();
	}

	// The boot ROM's flag sector at program flash 0, on a board the boot ROM starts directly (stubtool.py
	// write_rom_flag): made to name entry, or, with sector, made that sector (a restore: the backup's own flag sector,
	// which must start with the flag). writeProgram (romFlag) writes it while the application's start sector is blank,
	// which comes back last. Only that one sector is written; a protected region over it refuses it. Resolves true
	// when it was written, false when it already held that.
	async writeRomFlag(entry, { sector = null } = {}) {
		if (sector ? sector.length !== SECTOR || !hasRomFlag(sector) : !Number.isInteger(entry)) throw new StubError("not a boot ROM flag sector");
		try {
			protect.check(this.protect, "progmem", 0, SECTOR);
		} catch (e) {
			throw new StubError(e.message);
		}
		if (this.v6 && !this.configured) throw new StubError("the loader's radio configuration is not confirmed: refusing to write");
		const want = sector || romFlagSector(await this.dump("progmem", 0, SECTOR), entry);
		if (!(await this.verify("progmem", want, 0)).length) return false;	// by CRC: sector 0 read once per run
		for (let attempt = 1; ; attempt++) {
			const crc = (await this.writeSector(0, want)) ?? (await this.sums("progmem", 0, 1))[0].crc;
			if (crc === crc32(want)) break;
			this.log(`0x0: read back differs, writing it again (${attempt} of 3)`);
			if (attempt === 3) throw new StubError("0x0: the boot ROM flag sector reads back wrong after 3 writes");
		}
		if ((await this.verify("progmem", want, 0)).length) throw new StubError("verify after write: the boot ROM flag sector differs");
		this.log(`boot ROM flag at 0 now names 0x${u32le(want, 4).toString(16)}`);
		return true;
	}

	// ---- the LED on top of the radio, and leaving the loader

	// The APB clock, from timer 2 (clockMhz): sampled until it is certain, normally about 0.4 s. Throws when it can't be
	// measured: a UART rate from a wrong clock damages what goes through it
	async timerHz() {
		const at = [], grain = clockGrain(), coarse = grain > CLOCK_GRAIN;
		const most = clockLimits.most + (coarse ? clockLimits.perGrain * grain : 0);
		for (;;) {
			const s = performance.now();
			const v = u32le(await this.peek(TIMER2_VALUE, 4), 0);
			at.push({ s, r: performance.now(), v });
			const mhz = clockMhz(at, grain);
			if (mhz) return mhz * 1e6;
			if (performance.now() - at[0].s > most)
				throw new StubError("the radio's clock could not be measured, because this computer or the cable responds too irregularly. Close other programs and browser tabs, then try again");
			await sleep(coarse ? Math.max(clockLimits.pause, 2 * grain) : clockLimits.pause);
		}
	}

	// Status blink: slow while waiting (500 ms phases), fast while data moves (125 ms). Both LEDs full on make yellow.
	async setupLed(red, green) {
		const hz = this.uartHz || (await this.timerHz().catch(() => 24e6));	// only the blink's speed
		this.ledPerMs = Math.round(hz / 1000);
		await this.request(0x08, concat(new Uint8Array([red & 0xFF, green & 0xFF, 3]), be32(Math.round(hz * 0.5)),
			be32(Math.round(hz * 0.125)), be32(this.ledPerMs)));
	}

	// [[red, green, ms]] played by the radio itself; the status blink resumes after unless repeat or hold
	async ledSequence(steps, { repeat = false, hold = false, retries = this.retries } = {}) {
		const payload = [repeat | (hold << 1), steps.length];
		for (const [r, g, ms] of steps) payload.push((ms >> 8) & 0xFF, ms & 0xFF, r, g);
		await this.request(0x0A, Uint8Array.from(payload), { retries });
	}

	// Soft-reset the SoC: XIP quad off and the reset divider (the soft reset keeps it, and the ROM can't read flash at
	// RadioFoundry's), then SYS_SOFT_RSTN = 0. The boot ROM runs again and starts the firmware: a power cycle without the cycle.
	// The watchdog goes off first: RadioFoundry leaves it running while the stub feeds it, a soft reset may keep it, and the
	// bootloader never feeds it. RadioFoundry starts it again. The restart-cause mark goes first, so RadioFoundry's next start reports a
	// software restart, not the watchdog
	// Throws unless the request for the reset went out whole (resetSent): the pokes before it are answered, and the loader
	// answers a request that came damaged. A cable that is lost while the request leaves counts as not sent
	async resetChip() {
		this.resetSent = false;
		await this.poke(CRASH_SOFT_MARK, le32(CRASH_BOOT_SOFT));
		await this.poke(WDT_LOCK, le32(WDT_KEY));
		await this.poke(WDT_EN, le32(0));
		await this.poke(WDT_LOCK, le32(0));
		await this.poke(QUAD_ENABLE, le32(0));
		await this.poke(LCSFC_BAUDR, le32(4));
		for (let k = 0; ; k++) {
			await this.sendNoReply(0x03, concat(be32(SYS_SOFT_RSTN), le32(0)));
			if (this.s.lost && !isRadioUsb(this.s.port?.getInfo?.() || {})) throw new StubError("the cable was lost while the radio was asked to restart");
			const b = this.s.buf;
			if (!(b.length >= 6 && b[0] === 0x02 && b[5] === 0x03 && [OK, BADSUM, BADOP, TOOLONG].includes(b[1]))) break;
			if (k === 2) throw new StubError("the request to restart came damaged each time");
			this.log(`the request to restart came damaged, again (${k + 1} of 2)`);
			await this.drain(100, 1000);
		}
		this.resetSent = true;
	}
}

// The sector's 4096 bytes if they match the radio's CRC-32, else null
export function unpack(crc, method, data) {
	let sec;
	try {
		sec = method === 2 ? new Uint8Array(SECTOR).fill(0xFF) : method === 1 ? decodeBlock(data, SECTOR) : data;
	} catch (e) {
		return null;
	}
	return sec.length === SECTOR && crc32(sec) === crc ? sec : null;
}
