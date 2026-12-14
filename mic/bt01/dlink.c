// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the debug link (see dlink.h), written from RadioFoundry's own description of it
// (docs/spec/debuglink.md 2 and 3): the same frames, commands, status bytes and replies, for what a mic has.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "hw.h"
#include "keys.h"
#include "link.h"
#include "lcd.h"
#include "console.h"
#include "usbdump.h"
#include "dlink.h"
#include "ui.h"
#include "selfupd.h"
#include "audiotest.h"
#include "nr.h"

extern noinit_t con_prev;
extern uint32_t _sidata, _sdata, _edata;

#define SOF1		0xA5u
#define SOF2		0x5Au
#define HDR		6u
#define REQ_MAX		64u
#define REP_MAX		1024u
#define FRAME_MS	200u
#define LOGN		CON_LOG_RING	// console.c's log ring

enum { ST_OK, ST_UNKNOWN, ST_BAD_ARG, ST_BUSY, ST_UNAVAIL, ST_BAD_CRC, ST_TOO_LONG, ST_REFUSED };
enum {
	C_PING = 0x01, C_VERSION = 0x02, C_DIAG = 0x03, C_RESET_CNT = 0x04, C_SHOT = 0x05, C_KEY = 0x06, C_PTT = 0x07,
	C_LOG = 0x08, C_VIEW = 0x09, C_CHIP = 0x0B, C_MEM = 0x0C, C_REBOOT = 0x0D, C_CRASH = 0x1B, C_WDOG = 0x1D,
	C_SUPPORT = 0x25, C_HOLD = 0x29, C_BT = 0x2A, C_ERROR = 0xFF,
	C_TRACE = 0x40,		// the mic's own: the live trace's kinds (bt01_debug.py trace)
	C_SCREEN = 0x41,	// the mic's own: which way the screen is turned (bt01_debug.py screen)
	C_AUDIO = 0x43,		// the mic's own: microphone-path bench controls (audiotest.c)
	C_UPDATE = 0x42,	// the mic's own: a new build over USB (flash_mic.py; selfupd.c)
};

// ---- the frame parser ----
static uint8_t st, hn, crcn, cmd, seq, crcb[2];
static uint16_t len, got;
static uint8_t req[REQ_MAX];
static uint32_t last_ms;
static uint8_t frame[HDR + REP_MAX + 2];

static uint16_t crc16(uint16_t c, const uint8_t *p, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		c ^= (uint16_t)(p[i] << 8);
		for (int b = 0; b < 8; b++) {
			c = (c & 0x8000u) != 0u ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
		}
	}
	return c;
}

static void send_frame(uint8_t c, uint8_t s, unsigned n)
{
	frame[0] = SOF1;
	frame[1] = SOF2;
	frame[2] = c;
	frame[3] = s;
	frame[4] = (uint8_t)n;
	frame[5] = (uint8_t)(n >> 8);
	uint16_t k = crc16(0xFFFFu, frame + 2, 4u + n);
	frame[HDR + n] = (uint8_t)k;
	frame[HDR + n + 1u] = (uint8_t)(k >> 8);
	con_out_bin(frame, HDR + n + 2u);
}

static unsigned handle(uint8_t c, const uint8_t *r, unsigned n, uint8_t *o);

bool dl_feed(uint8_t c)
{
	switch (st) {
	case 0:
		if (c != SOF1) {
			return false;
		}
		st = 1;
		break;
	case 1:
		if (c != SOF2) {
			st = 0;
			return false;	// only the A5 is taken
		}
		st = 2;
		hn = 0;
		break;
	case 2:
		if (hn == 0u) {
			cmd = c;
		} else if (hn == 1u) {
			seq = c;
		} else if (hn == 2u) {
			len = c;
		} else {
			len |= (uint16_t)(c << 8);
		}
		if (++hn == 4u) {
			if (len > REQ_MAX) {
				frame[HDR] = ST_TOO_LONG;
				frame[HDR + 1u] = cmd;
				send_frame(C_ERROR, seq, 2);
				st = 0;		// the bytes after it are not skipped: they may be something else
				break;
			}
			got = 0;
			crcn = 0;
			st = len != 0u ? 3u : 4u;
		}
		break;
	case 3:
		req[got++] = c;
		if (got == len) {
			st = 4;
		}
		break;
	default:
		crcb[crcn++] = c;
		if (crcn == 2u) {
			st = 0;
			uint8_t h[4] = {cmd, seq, (uint8_t)len, (uint8_t)(len >> 8)};
			uint16_t k = crc16(crc16(0xFFFFu, h, 4), req, len);
			if (k != (uint16_t)(crcb[0] | crcb[1] << 8)) {
				frame[HDR] = ST_BAD_CRC;
				frame[HDR + 1u] = cmd;
				send_frame(C_ERROR, seq, 2);
				break;
			}
			con_text_off();		// a client of frames: no text output from here
			unsigned n = handle(cmd, req, len, frame + HDR);
			send_frame((uint8_t)(cmd | 0x80u), seq, n);
		}
		break;
	}
	last_ms = ms_now;
	return true;
}

// ---- helpers ----
static unsigned put16(uint8_t *o, unsigned at, uint32_t v)
{
	o[at] = (uint8_t)v;
	o[at + 1u] = (uint8_t)(v >> 8);
	return at + 2u;
}

static unsigned put32(uint8_t *o, unsigned at, uint32_t v)
{
	at = put16(o, at, v);
	return put16(o, at, v >> 16);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// key=value text appended at o + at, at most to REP_MAX; returns the new length
static unsigned kv(uint8_t *o, unsigned at, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static unsigned kv(uint8_t *o, unsigned at, const char *fmt, ...)
{
	if (at >= REP_MAX - 1u) {
		return at;
	}
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf((char *)o + at, REP_MAX - at, fmt, ap);
	va_end(ap);
	if (n < 0) {
		return at;
	}
	return at + ((unsigned)n < REP_MAX - at ? (unsigned)n : REP_MAX - at - 1u);
}

static const volatile uint32_t *const uid = (const volatile uint32_t *)0x1FFFF7E8u;

static uint32_t image_size(void)
{
	return (uint32_t)&_sidata - 0x08004000u + (uint32_t)((char *)&_edata - (char *)&_sdata);
}

static uint32_t flash_bytes(void)
{
	return (uint32_t)(*(const volatile uint16_t *)0x1FFFF7E0u) * 1024u;
}

static const char *const state_name[] = {"module", "hello", "sync", "run"};

// ---- delayed actions, injected keys, timers ----
static uint32_t apply_at;
static uint32_t reboot_at, crash_at, key_busy_until, ptt_until, shot_hold_until, loop_ms, max_gap, starve_ms;
static uint8_t crash_kind, wdg_kind, inj_key;
static bool ptt_on, starving;

uint8_t dl_key_take(void)
{
	uint8_t k = inj_key;
	inj_key = 0;
	return k;
}

bool dl_ptt(void)
{
	return ptt_on;
}

bool dl_ui_held(void)
{
	return (int32_t)(ms_now - shot_hold_until) < 0;
}

bool dl_wdg_starved(void)
{
	return starving;
}

void dl_poll(void)
{
	uint32_t now = ms_now;
	if (st != 0u && now - last_ms > FRAME_MS) {
		st = 0;			// a frame left incomplete: dropped
	}
	if (loop_ms != 0u && now - loop_ms > max_gap) {
		max_gap = now - loop_ms;
	}
	loop_ms = now;
	if (ptt_on && (int32_t)(now - ptt_until) >= 0) {
		ptt_on = false;
		con_log("debug link: injected PTT timed out");
	}
	if (apply_at != 0u && (int32_t)(now - apply_at) >= 0) {
		apply_at = 0;
		if (L.ptt || !su_ready()) {
			con_log("debug link: update not installed (%s)", L.ptt ? "PTT" : "not checked");
		} else {
			ui_installing();
			su_apply();		// doesn't return: the mic restarts into the new build
		}
	}
	if (reboot_at != 0u && (int32_t)(now - reboot_at) >= 0) {
		if (L.ptt) {
			reboot_at = 0;
			con_log("debug link: reboot aborted (PTT)");
		} else {
			sys_reset();
		}
	}
	if (crash_at != 0u && (int32_t)(now - crash_at) >= 0) {
		crash_at = 0;
		if (L.ptt) {
			con_log("debug link: crash test dropped (PTT)");
		} else if (crash_kind == 1u) {
			__asm volatile("udf #0");		// a CPU exception: the fault handler records it
		} else {
			for (;;) {				// a hang: the watchdog resets
			}
		}
	}
	if (wdg_kind == 2u) {
		for (;;) {			// spin, interrupts on: no feeds
		}
	} else if (wdg_kind == 3u) {
		__asm volatile("cpsid i");
		for (;;) {
		}
	}
}

// ---- BT: one AT line, the module's answer recorded for 2 s ----
static uint8_t bt_kept[256];
static uint16_t bt_got;
static uint32_t bt_until;

void dl_bt_rx(uint8_t c)
{
	if ((int32_t)(ms_now - bt_until) >= 0) {
		return;
	}
	if (bt_got < sizeof bt_kept) {
		bt_kept[bt_got] = c;
	}
	if (bt_got != 0xFFFFu) {
		bt_got++;
	}
}

// ---- SHA-256 of the image, a step per request (FIPS 180-4) ----
static uint32_t sh_h[8], sh_done;
static uint8_t sh_state;		// 0 not started, 1 pending, 2 done
static uint8_t sh_hex[65];
static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
	0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
	0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
	0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
	0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
	0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
	0xc67178f2,
};
#define ROR(x, n)	(((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(const uint8_t *p)
{
	uint32_t w[64], a[8];
	for (int i = 0; i < 16; i++) {
		w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
	}
	for (int i = 16; i < 64; i++) {
		uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	memcpy(a, sh_h, sizeof a);
	for (int i = 0; i < 64; i++) {
		uint32_t t1 = a[7] + (ROR(a[4], 6) ^ ROR(a[4], 11) ^ ROR(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
		uint32_t t2 = (ROR(a[0], 2) ^ ROR(a[0], 13) ^ ROR(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
		memmove(a + 1, a, 7 * sizeof a[0]);
		a[4] += t1;
		a[0] = t1 + t2;
	}
	for (int i = 0; i < 8; i++) {
		sh_h[i] += a[i];
	}
}

static void sha_step(void)
{
	static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c,
				       0x1f83d9ab, 0x5be0cd19};
	const uint8_t *img = (const uint8_t *)0x08004000u;
	uint32_t size = image_size();
	if (sh_state == 0u) {
		memcpy(sh_h, h0, sizeof sh_h);
		sh_done = 0;
		sh_state = 1;
	}
	uint32_t end = sh_done + 32768u;
	while (sh_done + 64u <= size && sh_done < end) {
		sha_block(img + sh_done);
		sh_done += 64u;
	}
	if (sh_done + 64u > size && sh_state == 1u && sh_done < end) {
		uint8_t b[128];
		uint32_t r = size - sh_done;
		memset(b, 0, sizeof b);
		memcpy(b, img + sh_done, r);
		b[r] = 0x80;
		unsigned n = r + 9u <= 64u ? 64u : 128u;
		uint64_t bits = (uint64_t)size * 8u;
		for (int i = 0; i < 8; i++) {
			b[n - 1u - (unsigned)i] = (uint8_t)(bits >> (8 * i));
		}
		sha_block(b);
		if (n == 128u) {
			sha_block(b + 64);
		}
		sh_done = size;
		for (int i = 0; i < 8; i++) {
			snprintf((char *)sh_hex + 8 * i, 9, "%08lx", (unsigned long)sh_h[i]);
		}
		sh_state = 2;
	}
}

// ---- views (docs/spec/debuglink.md 3.7): the sections a mic has; the others answer their name only ----
static const char *const sections[] = {
	"core", "channel", "dmr", "dmr_call", "dmr_stats", "hotspot", "link", "features", "dmr_data", "storage",
	"dmr_ext", "dmr_data_stats", "roam", "aprs", "aprs_set", "dmr_ip", "net", "snmp", "usrp", "sfr", "tasks",
	"crash", "watchdog", "reset", "air", "net_svc", "net_link", "cps", "board", "audio", "t3", "t3_svc", "t3_roam",
	"voice_cap", "t3_msg", "t3_ra", "p25", "p25_trunk", "nxdn", "power", "dmrip", "sensors",
};
#define NSECT	(sizeof sections / sizeof sections[0])

static unsigned view(unsigned sec, uint8_t *o, unsigned at)
{
	at = kv(o, at, "section=%s\n", sections[sec]);
	if (sec == 0u) {
		at = kv(o, at, "view=6\nstate=%s\nserial=%lu\n", L.state < 4u ? state_name[L.state] : "?",
			(unsigned long)L.gen);
	} else if (sec == 1u) {
		for (int i = 0; i < 2; i++) {
			if (L.ch[i].valid) {
				at = kv(o, at, "mic.ch%d.name=%s\nmic.ch%d.rx_hz=%lu\nmic.ch%d.flags=%u\nmic.zone%d=%s\n", i,
					L.ch[i].name, i, (unsigned long)L.ch[i].freq10 * 10u, i, L.ch[i].flags, i, L.zname[i]);
			}
		}
	} else if (sec == 6u) {
		at = kv(o, at, "uptime_ms=%lu\nui.screen=%s\ninput.injected=%d\n", (unsigned long)ms_now,
			L.state == L_RUN ? "home" : "boot", inj_key != 0u || ptt_on);
		at = kv(o, at, "mic.link=%s\nmic.port=%s\nmic.module=%d\nmic.module_ver=%s\nmic.bt_conn=%d\n",
			L.state < 4u ? state_name[L.state] : "?",
			L.port == PORT_BT ? "bt" : L.port == PORT_CABLE ? "cable" : "none", L.module, L.module_ver,
			link_bt_conn);
		at = kv(o, at, "mic.radio_ver=%s\nmic.rx_frames=%lu\nmic.tx_frames=%lu\nmic.sync=%u/%u\nmic.ptt=%d\n",
			L.radio_ver, (unsigned long)L.rx_frames, (unsigned long)L.tx_frames, L.sync_done, L.sync_total,
			L.ptt);
		at = kv(o, at, "mic.rf=%d\nmic.rf_live=%d\nmic.rf_age=%lu\nmic.rf_flags=0x%02x\nmic.rf_mv=%u\nmic.rf_rx_band=%u\nmic.rf_dual=%u\n", L.rf, link_rf(),
			(unsigned long)(L.rf_ms != 0u ? ms_now - L.rf_ms : 0u), L.rfi.flags, L.rfi.supply_mv, L.rfi.rx_band, L.rfi.dual);
		at = kv(o, at, "mic.call=%s\nmic.audio=%d\nmic.usb=%s\nmic.trace=%u\n", L.call, L.audio, usb_status(),
			con_get_trace());
		at = kv(o, at, "mic.nr=%d\nmic.nr_asleep=%d\nmic.nr_tx=%u\nmic.nr_rx=%u\nmic.nr_writes=%lu\nmic.nr_acks=%lu\n"
			"mic.nr_last=0x%02lx\n",
			nr_stat.present, nr_stat.asleep, nr_stat.tx_mode, nr_stat.rx_mode, (unsigned long)nr_stat.writes,
			(unsigned long)nr_stat.addr_acks, (unsigned long)nr_stat.last_cmd);
	} else if (sec == 21u) {
		const noinit_t *p = &con_prev;
		bool valid = p->magic == NOINIT_MAGIC && p->fmagic == FAULT_MAGIC;
		at = kv(o, at, "crash.built=1\ncrash.valid=%d\n", valid);
		if (valid) {
			at = kv(o, at, "crash.arch=1\ncrash.kind=1\ncrash.cause=%lu\ncrash.flags=0\ncrash.count=1\n",
				(unsigned long)p->exc);
			at = kv(o, at, "crash.pc=%08lx\ncrash.lr=%08lx\ncrash.sp=%08lx\ncrash.psr=%08lx\n",
				(unsigned long)p->pc, (unsigned long)p->lr, (unsigned long)p->sp, (unsigned long)p->psr);
			at = kv(o, at, "crash.status=%08lx,%08lx,%08lx,%08lx\ncrash.uptime_ms=%lu\ncrash.build=00000000\n",
				(unsigned long)p->cfsr, (unsigned long)p->hfsr, (unsigned long)p->bfar,
				(unsigned long)p->mmfar, (unsigned long)p->up_ms);
		}
		if (p->magic == NOINIT_MAGIC) {
			at = kv(o, at, "mic.prev_stage=%lu\nmic.prev_up_ms=%lu\n", (unsigned long)p->stage,
				(unsigned long)p->up_ms);
		}
	} else if (sec == 22u) {
		at = kv(o, at, "watchdog.built=1\nwatchdog.timeout_ms=2000\nwatchdog.starving=%d\n"
			"watchdog.idle_age_ms=%lu\nwatchdog.max_gap_ms=%lu\nwatchdog.regs=%lx,%lx,%lx\n", starving,
			(unsigned long)(ms_now - loop_ms), (unsigned long)max_gap, (unsigned long)REG32(0x40003004u),
			(unsigned long)REG32(0x40003008u), (unsigned long)REG32(0x4000300Cu));
		if (starving) {
			at = kv(o, at, "watchdog.starved_ms=%lu\n", (unsigned long)(ms_now - starve_ms));
		}
	} else if (sec == 23u) {
		char rc[80];
		con_reset_cause(rc, sizeof rc);
		at = kv(o, at, "reset.cause=%s\nreset.flags=%08lx\nreset.starts=%lu\n", rc, (unsigned long)con_rst_flags,
			(unsigned long)con_boot_no);
	} else if (sec == 28u) {
		at = kv(o, at, "board.name=BT01 mic\nboard.mcu=AT32F403A\nboard.clock_mhz=%lu\nboard.systick=%d\n",
			(unsigned long)(hclk_hz / 1000000u), systick_ok);
	}
	return at;
}

// ---- READ_MEM's windows: memory, or registers (aligned words only). Never the peripherals (the flash controller
// among them): a read there can clear a flag, and unmapped holes fault the bus ----
static bool mem_ok(uint32_t a, uint32_t n, bool *words)
{
	static const struct {
		uint32_t lo, hi;
		bool words;
	} win[] = {
		{0x20000000u, 0x2000C100u, false},	// SRAM this firmware uses, and the record block above the stack
		{0x1FFFF7E0u, 0x1FFFF7F4u, false},	// flash size, unique ID
		{0x1FFFF800u, 0x1FFFF830u, false},	// user system data (readout protection)
		{0xE000E100u, 0xE000E4F0u, true},	// NVIC
		{0xE000ED00u, 0xE000ED90u, true},	// SCB
		{0xE0042000u, 0xE0042004u, true},	// debug ID code
	};
	if (n == 0u) {
		return false;
	}
	if (a >= 0x08000000u && a + n <= 0x08000000u + flash_bytes() && a + n > a) {
		*words = false;
		return true;
	}
	for (unsigned i = 0; i < sizeof win / sizeof win[0]; i++) {
		if (a >= win[i].lo && a + n <= win[i].hi && a + n > a) {
			*words = win[i].words;
			return !win[i].words || ((a | n) & 3u) == 0u;
		}
	}
	return false;
}

// Actions 1-27 (debuglink.md 3.4) to the mic's keys
static uint8_t action_key(uint8_t a)
{
	static const uint8_t map[] = {
		[1] = K_UP, [2] = K_DOWN, [3] = K_CHDN, [4] = K_CHUP, [5] = K_MENU, [6] = K_EXIT, [7] = 11, [8] = 12,
		[9] = 1, [10] = 2, [11] = 3, [12] = 4, [13] = 5, [14] = 6, [15] = 7, [16] = 8, [17] = 9, [18] = 10,	// digits 0-9: codes 1-10
		[24] = K_P1, [25] = K_P2, [26] = K_P3,
	};
	return a < sizeof map ? map[a] : 0u;
}

static unsigned ptt_set(bool down, uint32_t max_ms, uint8_t *o)
{
	if (max_ms == 0u || max_ms > 10000u) {
		max_ms = 10000u;
	}
	ptt_on = down;
	ptt_until = ms_now + max_ms;
	o[0] = ST_OK;
	return put16(o, 1, max_ms);
}

// ---- the commands ----
static unsigned handle(uint8_t c, const uint8_t *r, unsigned n, uint8_t *o)
{
	unsigned at = 1;
	o[0] = ST_OK;
	switch (c) {
	case C_PING:
		memcpy(o + 1, r, n);
		return 1u + n;
	case C_VERSION:
		at = kv(o, at, "proto=1\nview=6\ngit=00000000\nboard=BT01\nfeatures=USB,DEBUGLINK,BT01_MIC\n"
			"display=%ux%ux16\ninset=0,0,0,0\nuptime_ms=%lu\nreq_max=64\nreply_max=1024\n"
			"inject_max_ms=10000\nsource=local\nbuild=BT01 mic test firmware Alpha %d, %s %s\n", LCD_W, LCD_H,
			(unsigned long)ms_now, BUILD_NO, __DATE__, __TIME__);
		return at;
	case C_DIAG: {
		at = put32(o, at, ms_now);
		o[at++] = 0xFF;
		char rc[80];
		con_reset_cause(rc, sizeof rc);
		at = kv(o, at, "mic link %s port %s module %s bt %s\n", L.state < 4u ? state_name[L.state] : "?",
			L.port == PORT_BT ? "bt" : L.port == PORT_CABLE ? "cable" : "none",
			L.module ? L.module_ver : "-", link_bt_conn ? "connected" : "-");
		at = kv(o, at, "mic frames rx %lu tx %lu sync %u/%u ptt %d radio %s\n", (unsigned long)L.rx_frames,
			(unsigned long)L.tx_frames, L.sync_done, L.sync_total, L.ptt, L.radio_ver);
		at = kv(o, at, "mic clock %lu MHz systick %s, %s\n", (unsigned long)(hclk_hz / 1000000u),
			systick_ok ? "ok" : "polled", usb_status());
		at = kv(o, at, "mic keys %u ptt %d power %d adc PA1 %u PC4 %u PA6 %u\n", keys_held(), key_ptt(),
			key_power(), adc_read(1), adc_read(14), adc_read(6));
		at = kv(o, at, "mic reset %s, start %lu, loop gap max %lu ms\n", rc, (unsigned long)con_boot_no,
			(unsigned long)max_gap);
		return at;
	}
	case C_RESET_CNT:
		L.rx_frames = L.tx_frames = 0;
		max_gap = 0;
		return put32(o, at, ms_now);
	case C_SHOT: {
		const uint32_t total = (uint32_t)LCD_W * LCD_H * 2u;
		uint32_t off = 0, want = 0;
		if (n == 6u) {
			off = get32(r);
			want = (uint32_t)(r[4] | r[5] << 8);
		} else if (n != 0u) {
			o[0] = ST_BAD_ARG;	// the packed form (format 3) isn't here: the host falls back to RGB565
			return 1;
		}
		if (n == 6u && (off >= total || want == 0u)) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		if (want > 1000u) {
			want = 1000u;
		}
		if (want > total - off) {
			want = total - off;
		}
		off &= ~1u;
		want &= ~1u;
		at = put16(o, at, LCD_W);
		at = put16(o, at, LCD_H);
		o[at++] = 16;
		o[at++] = 1;		// RGB565 little endian
		memset(o + at, 0, 4);	// no insets
		at += 4u;
		at = put32(o, at, total);
		at = put32(o, at, off);
		if (want != 0u) {
			lcd_read(off / 2u, want / 2u, o + at);	// read back from the panel's own memory
			at += want;
		}
		shot_hold_until = ms_now + 1000u;
		return at;
	}
	case C_KEY: {
		if (n < 1u) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		if (r[0] == 2u) {
			return 1;	// wake: the screen is always lit
		}
		if ((int32_t)(ms_now - key_busy_until) < 0 || inj_key != 0u) {
			o[0] = ST_BUSY;
			return 1;
		}
		if ((r[0] == 0u && n >= 3u) || (r[0] == 3u && n >= 4u)) {
			uint8_t a = r[1];
			if (a == 19u) {		// PTT
				uint32_t ms = r[0] == 3u ? (uint32_t)(r[2] | r[3] << 8) : 10000u;
				if (r[0] == 0u && r[2] != 3u && r[2] != 4u) {
					o[0] = ST_BAD_ARG;
					return 1;
				}
				ptt_set(r[0] == 3u || r[2] == 3u, ms, o);
				return 1;
			}
			uint8_t k = action_key(a);
			if (k == 0u) {
				o[0] = ST_UNAVAIL;
				return 1;
			}
			inj_key = k;
			key_busy_until = ms_now + 120u;
			con_trace(TR_KEYS, "debug link: key %u %s injected", k, key_name(k));
			return 1;
		}
		o[0] = r[0] == 1u ? ST_UNAVAIL : ST_BAD_ARG;
		return 1;
	}
	case C_PTT:
		if (n != 1u && n != 3u) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		return ptt_set(r[0] != 0u, n == 3u ? (uint32_t)(r[1] | r[2] << 8) : 10000u, o);
	case C_LOG: {
		static uint32_t cur;
		if (n >= 1u && r[0] == 1u) {
			cur = 0;	// from the oldest line kept (the BT01 page's "Save the mic's log": every read whole)
		}
		uint32_t dropped = 0, lo = log_total > LOGN ? log_total - LOGN : 0u;
		if (cur < lo) {
			dropped = 1;		// at least one line lost: the ring went round
			cur = lo;
			while (cur < log_total && con_log_byte(cur) != '\n') {
				cur++;
			}
			if (cur < log_total) {
				cur++;
			}
		}
		at = put32(o, at, dropped);
		unsigned more_at = at++;
		uint32_t end = cur, last_nl = cur;
		while (end < log_total && at + (end - cur) < REP_MAX) {
			if (con_log_byte(end) == '\n') {
				last_nl = end + 1u;
			}
			end++;
		}
		for (uint32_t i = cur; i < last_nl; i++) {
			o[at++] = (uint8_t)con_log_byte(i);
		}
		cur = last_nl;
		o[more_at] = cur < log_total ? 1u : 0u;
		return at;
	}
	case C_VIEW: {
		if (n < 1u || r[0] >= NSECT) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		at = put32(o, at, ms_now);
		o[at++] = r[0] + 1u < NSECT ? (uint8_t)(r[0] + 1u) : 0xFFu;
		return view(r[0], o, at);
	}
	case C_CHIP: {
		const volatile uint8_t *usd = (const volatile uint8_t *)0x1FFFF800u;
		at = put32(o, at, REG32(0xE0042000u));
		at = put16(o, at, *(const volatile uint16_t *)0x1FFFF7E0u);
		for (int i = 0; i < 3; i++) {
			at = put32(o, at, uid[i]);
		}
		at = put32(o, at, *(const volatile uint32_t *)0x1FFFF800u);	// "OPTCR": the USD's first word
		o[at++] = usd[0] == 0xA5u ? 0u : 1u;		// readout protection off only with FAP 0xA5
		o[at++] = usd[0];
		at = put16(o, at, 0);
		o[at++] = 0xFF;
		o[at++] = usd[2];				// SSB, the user bits
		o[at++] = 3;					// family: AT32 (this one an AT32F403A)
		return at;
	}
	case C_MEM: {
		bool words = false;
		if (n != 6u) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		uint32_t a = get32(r), k = (uint32_t)(r[4] | r[5] << 8);
		if (k == 0u || k > 1000u) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		if (!mem_ok(a, k, &words)) {
			o[0] = ST_REFUSED;
			return 1;
		}
		at = put32(o, at, a);
		if (words) {
			for (uint32_t i = 0; i < k; i += 4u) {
				at = put32(o, at, REG32(a + i));
			}
		} else {
			memcpy(o + at, (const void *)a, k);
			at += k;
		}
		return at;
	}
	case C_REBOOT: {
		if (n != 5u) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		uint8_t why = r[0] != 0u ? 2u : get32(r + 1) != uid[0] ? 1u : L.ptt ? 3u : 0u;
		if (why != 0u) {
			o[0] = ST_REFUSED;
		} else {
			reboot_at = ms_now + 250u;
			con_log("debug link: reboot in 250 ms");
		}
		o[1] = why;
		return 2;
	}
	case C_CRASH:
		if (n == 1u && r[0] == 0u) {
			con_prev.fmagic = 0;
			noinit.fmagic = 0;
			return 1;
		}
		if (n == 6u && r[0] == 1u) {
			if (get32(r + 2) != 0x48535243u || L.ptt) {
				o[0] = ST_REFUSED;
			} else if (r[1] != 1u && r[1] != 3u) {
				o[0] = ST_UNAVAIL;		// trap and hang only
			} else {
				crash_kind = r[1];
				crash_at = ms_now + 100u;
				con_log("debug link: crash test %u in 100 ms", r[1]);
			}
			return 1;
		}
		o[0] = ST_BAD_ARG;
		return 1;
	case C_WDOG:
		if (n == 1u && r[0] == 0u) {
			max_gap = 0;
			return 1;
		}
		if (n == 6u && r[0] == 1u) {
			if (get32(r + 2) != 0x474F4457u || L.ptt) {
				o[0] = ST_REFUSED;
			} else if (r[1] >= 1u && r[1] <= 3u) {
				con_log("debug link: watchdog test %u: feeds stop", r[1]);
				starving = true;
				starve_ms = ms_now;
				wdg_kind = r[1];	// 2, 3 spin from the next main-loop pass
			} else {
				o[0] = ST_BAD_ARG;
			}
			return 1;
		}
		o[0] = n >= 1u && r[0] == 2u ? ST_UNAVAIL : ST_BAD_ARG;
		return 1;
	case C_SUPPORT:
		if (n == 1u && r[0] == 0u) {
			return kv(o, at, "source=local\nrepo=RadioFoundry-drafts/bt01-mic-fw\nhw.mcu=AT32F403A\n"
				  "hw.display=240x320 RGB565 (turnable), 8080 bus\nhw.board=AnyTone BT01 hand mic\nimage.addr=0x08004000\n"
				  "image.size=%lu\n", (unsigned long)image_size());
		}
		if (n == 1u && r[0] == 1u) {
			if (sh_state != 2u) {
				sha_step();
			}
			if (sh_state == 2u) {
				return kv(o, at, "image.state=done\nimage.sha256=%s\n", (const char *)sh_hex);
			}
			return kv(o, at, "image.state=pending\nimage.done=%lu\nimage.size=%lu\n", (unsigned long)sh_done,
				  (unsigned long)image_size());
		}
		o[0] = ST_BAD_ARG;
		return 1;
	case C_HOLD:
		return 1;		// the port is the debug link's anyway
	case C_BT:
		if (n >= 1u && r[0] == 0u) {
			char line[64];
			unsigned k = n - 1u;
			if (k < 2u || k > 60u || r[1] != 'A' || r[2] != 'T') {
				o[0] = ST_BAD_ARG;
				return 1;
			}
			for (unsigned i = 0; i < k; i++) {
				if (r[1 + i] < ' ' || r[1 + i] > '~') {
					o[0] = ST_BAD_ARG;
					return 1;
				}
				line[i] = (char)r[1 + i];
			}
			line[k] = '\0';
			if (strstr(line, "BAUD") != NULL) {
				o[0] = ST_BAD_ARG;
				return 1;
			}
			if (!L.module) {
				o[0] = ST_UNAVAIL;
				return 1;
			}
			bt_got = 0;
			bt_until = ms_now + 2000u;
			link_at_raw(line);
			return 1;
		}
		if (n == 1u && r[0] == 1u) {
			o[at++] = (int32_t)(ms_now - bt_until) < 0 ? 2u : 0u;
			at = put16(o, at, bt_got);
			unsigned k = bt_got < sizeof bt_kept ? bt_got : sizeof bt_kept;
			memcpy(o + at, bt_kept, k);
			return at + k;
		}
		o[0] = n >= 1u && r[0] == 2u ? ST_UNAVAIL : ST_BAD_ARG;
		return 1;
	case C_TRACE:
		if (n == 1u) {
			con_set_trace(r[0]);
		}
		o[at++] = con_get_trace();
		return at;
	case C_UPDATE: {
		// 0 begin (size, CRC-32), 1 data (offset, bytes), 2 check, 3 install (the UID token, as REBOOT); the reply
		// carries selfupd's result and the bytes received so far
		unsigned res = SU_ORDER;
		if (n == 9u && r[0] == 0u) {
			res = su_begin(get32(r + 1), get32(r + 5));
			con_log("debug link: update begins, %lu bytes: %u", (unsigned long)get32(r + 1), res);
		} else if (n >= 5u && r[0] == 1u) {
			res = su_data(get32(r + 1), r + 5, n - 5u);
		} else if (n == 1u && r[0] == 2u) {
			res = su_check();
			con_log("debug link: update checked: %u", res);
		} else if (n == 5u && r[0] == 3u) {
			if (get32(r + 1) != uid[0] || L.ptt || !su_ready()) {
				o[0] = ST_REFUSED;
				return 1;
			}
			res = SU_OK;
			apply_at = ms_now + 300u;
			con_log("debug link: installing the update in 300 ms");
		} else {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		o[at++] = (uint8_t)res;
		return put32(o, at, su_received());
	}
	case C_AUDIO:
		// 0 state; 1 PA13 level; 2 bytes to the audio chip (I2C 0xF0). Reply: PC8, PA13, acknowledged count
		if (n == 2u && r[0] == 1u) {
			at_set_pa13(r[1] != 0u);
			con_log("audio test: PA13 %u", r[1] != 0u);
		} else if (n >= 2u && n <= 17u && r[0] == 2u) {
			o[3] = (uint8_t)at_i2c_write(r + 1, n - 1u);
			con_log("audio test: chip write %u bytes, %u acknowledged", n - 1u, o[3]);
		} else if (n == 2u && r[0] == 4u) {
			at_i2c_speed(r[1]);
			con_log("audio test: I2C half period %u us", r[1]);
		} else if (n == 1u && r[0] == 5u) {
			uint8_t lines[2];
			unsigned k = at_i2c_scan(o + 6, 16u, lines);
			o[1] = at_present();
			o[2] = at_pa13();
			o[3] = (uint8_t)k;
			o[4] = lines[0];
			o[5] = lines[1];
			con_log("audio test: I2C scan, %u answer", k);
			return 6u + (k < 16u ? k : 16u);
		} else if (n == 2u && r[0] == 6u) {
			at_i2c_idle_low(r[1]);
			con_log("audio test: I2C lines low %u ms", r[1]);
		} else if (n == 2u && r[0] == 3u) {
			at_tone(r[1]);
			con_log("audio test: tone %u", r[1]);
		} else if (!(n == 1u && r[0] == 0u)) {
			o[0] = ST_BAD_ARG;
			return 1;
		}
		o[1] = at_present();
		o[2] = at_pa13();
		if (!(n >= 2u && r[0] == 2u)) {
			o[3] = 0;
		}
		return 4;
	case C_SCREEN:
		if (n == 1u) {
			if (r[0] >= ORIENT_N) {
				o[0] = ST_BAD_ARG;
				return 1;
			}
			ui_orient(r[0]);
		}
		o[at++] = (uint8_t)lcd_orientation();
		return at;
	default:
		o[0] = ST_UNKNOWN;
		return 1;
	}
}
