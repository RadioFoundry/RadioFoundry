// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the debug link's commands (see dlink.h), on the shared framing (dl_frame.h) and
// command numbers (debuglink_proto.h)
#include <string.h>
#include "pins.h"
#include "app/image_stamp.h"
#include "crash/crash.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_fmt.h"
#include "debuglink/dl_frame.h"
#include "hal_watchdog.h"
#include "stubentry/stub_load.h"
#include "support/sha256.h"
#include "usb/usb_device.h"
#include "../../platform/cortexm/app_image.h"
#include "../../stub/gd32f30x/gd32stub_header.h"
#include "hw.h"
#include "keys.h"
#include "link.h"
#include "lcd.h"
#include "console.h"
#include "dlink.h"
#include "ui.h"
#include "flash_bt01.h"
#include "nr.h"
#include "settings.h"

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif
#ifndef RFOUNDRY_RELEASE
#define RFOUNDRY_RELEASE ""
#endif
#ifndef RFOUNDRY_GIT_TIME
#define RFOUNDRY_GIT_TIME 0u
#endif

#define LOGN		CON_LOG_RING	// console.c's log ring
#define INJECT_MAX_MS	10000u

static dl_parser_t parser;
static uint8_t reply[DL_HDR + DL_REPLY_MAX + 2u];

static void write_out(const uint8_t *b, size_t n)
{
	(void)usb_cdc_stream.write(b, n);
}

static size_t handle(uint8_t cmd, const uint8_t *r, uint16_t n, uint8_t *o, size_t cap);

size_t dl_feed(const uint8_t *b, size_t n)
{
	if (parser.reply_cap == 0u) {
		dl_parser_init(&parser);
	}
	if (!dl_parser_in_frame(&parser, ms_now) && b[0] != DL_SOF1) {
		return 0;
	}
	return dl_parser_feed(&parser, b, n, ms_now, handle, write_out, reply);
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

static uint32_t uid0(void)
{
	hal_chip_t c;
	mcu_system.chip(&c);
	return c.uid[0];
}

static const char *const state_name[] = {"module", "hello", "sync", "run"};

// ---- delayed actions, injected keys, timers ----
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

// ---- the flash stub's entry (DL_CMD_STUB, docs/spec/stub-entry.md): an update. The image waits in a buffer of its own,
// as a mic has no frame buffer to lend; the platform copies it down and jumps ----
static uint8_t stub_image[GD32STUB_IMAGE_MAX] __attribute__((aligned(4)));
static stub_load_t stub;
static bool stub_go;
static uint32_t stub_pc;

static size_t stub_request(const uint8_t *r, uint16_t n, uint8_t *o, size_t cap)
{
	if (stub.region == NULL) {
		stub_load_init(&stub, stub_image, sizeof stub_image, GD32STUB_RUN_ADDR);
		stub.image_ok = gd32_stub_image_ok;
	}
	bool enter = false;
	stub.transmitting = L.ptt;
	size_t k = stub_load_request(&stub, r, n, o, cap, &enter, &stub_pc);
	stub_go = stub_go || enter;
	return k;
}

// After the ENTER's reply has gone out: a setting still waiting is saved, the last erase ends, and the screen says what
// goes on (the panel keeps the picture)
static void stub_service(void)
{
	if (!stub_go) {
		return;
	}
	stub_go = false;
	delay_ms(100);
	settings_flush();
	flash2_settle();
	ui_installing();
	(void)gd32_enter_stub_staged(stub_image, stub.total_len, stub_pc);
	con_log("debug link: the flash stub was refused");
}

void dl_poll(void)
{
	uint32_t now = ms_now;
	if (loop_ms != 0u && now - loop_ms > max_gap) {
		max_gap = now - loop_ms;
	}
	loop_ms = now;
	if (ptt_on && (int32_t)(now - ptt_until) >= 0) {
		ptt_on = false;
		con_log("debug link: injected PTT timed out");
	}
	stub_service();
	if (reboot_at != 0u && (int32_t)(now - reboot_at) >= 0) {
		if (L.ptt) {
			reboot_at = 0;
			con_log("debug link: reboot aborted (PTT)");
		} else {
			settings_flush();
			flash2_settle();
			sys_reset(CRASH_WHY_DEBUGLINK);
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
		__disable_irq();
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

// ---- SHA-256 of the image, a step per request ----
static sha256_t sha;
static uint32_t sh_done;
static uint8_t sh_state;		// 0 not started, 1 pending, 2 done
static char sh_hex[2u * SHA256_LEN + 1u];

static void sha_step(void)
{
	uint32_t addr, size;
	cortexm_image(&addr, &size);
	if (sh_state == 0u) {
		sha256_init(&sha);
		sh_done = 0;
		sh_state = 1;
	}
	uint32_t n = size - sh_done < 32768u ? size - sh_done : 32768u;
	sha256_update(&sha, (const void *)(uintptr_t)(addr + sh_done), n);
	sh_done += n;
	if (sh_done == size) {
		uint8_t d[SHA256_LEN];
		sha256_final(&sha, d);
		for (unsigned i = 0; i < SHA256_LEN; i++) {
			dl_fmt(sh_hex + 2u * i, 3, "%02x", d[i]);
		}
		sh_state = 2;
	}
}

// ---- views (docs/spec/debuglink.md 3.7): the sections a mic has; the others answer their name only ----
#define VIEW_NAME(id, n, name)	[n] = name,
static const char *const sections[] = { DL_VIEW_TABLE(VIEW_NAME) };
#define NSECT	(sizeof sections / sizeof sections[0])

static void view(unsigned sec, dl_text_t *t)
{
	dl_text(t, "section=%s\n", sections[sec]);
	if (sec == DL_VIEW_CORE) {
		dl_text(t, "view=%u\nstate=%s\nserial=%lu\n", DL_VIEW_VERSION, L.state < 4u ? state_name[L.state] : "?",
			(unsigned long)L.gen);
	} else if (sec == DL_VIEW_CHANNEL) {
		for (int i = 0; i < 2; i++) {
			if (L.ch[i].valid) {
				dl_text(t, "mic.ch%d.name=%s\nmic.ch%d.rx_hz=%lu\nmic.ch%d.flags=%u\nmic.zone%d=%s\n", i,
					L.ch[i].name, i, (unsigned long)L.ch[i].freq10 * 10u, i, L.ch[i].flags, i, L.zname[i]);
			}
		}
	} else if (sec == DL_VIEW_LINK) {
		dl_text(t, "uptime_ms=%lu\nui.screen=%s\ninput.injected=%d\n", (unsigned long)ms_now,
			L.state == L_RUN ? "home" : "boot", inj_key != 0u || ptt_on);
		dl_text(t, "mic.link=%s\nmic.port=%s\nmic.module=%d\nmic.module_ver=%s\nmic.bt_conn=%d\n",
			L.state < 4u ? state_name[L.state] : "?",
			L.port == PORT_BT ? "bt" : L.port == PORT_CABLE ? "cable" : "none", L.module, L.module_ver,
			link_bt_conn);
		dl_text(t, "mic.radio_ver=%s\nmic.rx_frames=%lu\nmic.tx_frames=%lu\nmic.sync=%u/%u\nmic.ptt=%d\n",
			L.radio_ver, (unsigned long)L.rx_frames, (unsigned long)L.tx_frames, L.sync_done, L.sync_total,
			L.ptt);
		dl_text(t, "mic.rf=%d\nmic.rf_live=%d\nmic.rf_age=%lu\nmic.rf_flags=0x%02x\nmic.rf_mv=%u\nmic.rf_rx_band=%u\nmic.rf_dual=%u\n", L.rf, link_rf(),
			(unsigned long)(L.rf_ms != 0u ? ms_now - L.rf_ms : 0u), L.rfi.flags, L.rfi.supply_mv, L.rfi.rx_band, L.rfi.dual);
		dl_text(t, "mic.call=%s\nmic.audio=%d\nmic.trace=%u\n", L.call, L.audio,
			con_get_trace());
		dl_text(t, "mic.nr=%d\nmic.nr_asleep=%d\nmic.nr_tx=%u\nmic.nr_rx=%u\nmic.nr_writes=%lu\nmic.nr_acks=%lu\n"
			"mic.nr_last=0x%02lx\n",
			nr_stat.present, nr_stat.asleep, nr_stat.tx_mode, nr_stat.rx_mode, (unsigned long)nr_stat.writes,
			(unsigned long)nr_stat.addr_acks, (unsigned long)nr_stat.last_cmd);
	} else if (sec == DL_VIEW_CRASH) {
		debuglink_view_crash(t);
	} else if (sec == DL_VIEW_WATCHDOG) {
		dl_text(t, "watchdog.built=1\nwatchdog.timeout_ms=%lu\nwatchdog.starving=%d\nwatchdog.idle_age_ms=%lu\n"
			"watchdog.max_gap_ms=%lu\n", (unsigned long)hal_watchdog_timeout_ms(), starving,
			(unsigned long)(ms_now - loop_ms), (unsigned long)max_gap);
		if (starving) {
			dl_text(t, "watchdog.starved_ms=%lu\n", (unsigned long)(ms_now - starve_ms));
		}
	} else if (sec == DL_VIEW_RESET) {
		debuglink_view_reset(t);
	} else if (sec == DL_VIEW_BOARD) {
		dl_text(t, "board.name=BT01\nboard.mcu=AT32F403A\nboard.clock_mhz=%lu\n",
			(unsigned long)(SystemCoreClock / 1000000u));
	}
}

// READ_MEM's windows are the platform's (memory, and registers a read can't disturb)
static bool mem_ok(uint32_t a, uint32_t n)
{
	hal_mem_window_t w;
	for (unsigned i = 0; mcu_system.mem_window(i, &w); i++) {
		if (a >= w.lo && a <= w.hi && n - 1u <= w.hi - a) {
			return !w.words || ((a | n) & 3u) == 0u;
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
	if (max_ms == 0u || max_ms > INJECT_MAX_MS) {
		max_ms = INJECT_MAX_MS;
	}
	ptt_on = down;
	ptt_until = ms_now + max_ms;
	o[0] = DL_ST_OK;
	return put16(o, 1, max_ms);
}

// ---- the commands ----
static size_t handle(uint8_t c, const uint8_t *r, uint16_t n, uint8_t *o, size_t cap)
{
	unsigned at = 1;
	dl_text_t t;
	o[0] = DL_ST_OK;
	switch (c) {
	case DL_CMD_PING:
		memcpy(o + 1, r, n);
		return 1u + n;
	case DL_CMD_VERSION:
		dl_text_init(&t, (char *)o + 1, cap - 1u);
		dl_text(&t, "proto=%u\nview=%u\ngit=%s\ngit_time=%lu\n", DL_PROTO_VERSION, DL_VIEW_VERSION, RFOUNDRY_GIT,
			(unsigned long)RFOUNDRY_GIT_TIME);
		if (RFOUNDRY_RELEASE[0] != '\0') {
			dl_text(&t, "release=%s\n", RFOUNDRY_RELEASE);
		}
		dl_text(&t, "board=BT01\nfeatures=USB,DEBUGLINK,STUB_ENTRY,CRASH_LOG\ncodec=none\ndisplay=%dx%dx16\n"
			"inset=0,0,0,0\nuptime_ms=%lu\nreq_max=%u\nreply_max=%u\ninject_max_ms=%u\n", LCD_W, LCD_H,
			(unsigned long)ms_now, DL_REQ_MAX, DL_REPLY_MAX, INJECT_MAX_MS);
		return 1u + t.len;
	case DL_CMD_STUB:
		return stub_request(r, n, o, cap);
	case DL_CMD_GET_DIAG:
		at = put32(o, at, ms_now);
		o[at++] = 0xFF;
		dl_text_init(&t, (char *)o + at, cap - at);
		dl_text(&t, "mic link %s port %s module %s bt %s\n", L.state < 4u ? state_name[L.state] : "?",
			L.port == PORT_BT ? "bt" : L.port == PORT_CABLE ? "cable" : "none",
			L.module ? L.module_ver : "-", link_bt_conn ? "connected" : "-");
		dl_text(&t, "mic frames rx %lu tx %lu sync %u/%u ptt %d radio %s\n", (unsigned long)L.rx_frames,
			(unsigned long)L.tx_frames, L.sync_done, L.sync_total, L.ptt, L.radio_ver);
		dl_text(&t, "mic keys %u ptt %d power %d adc battery %u side %u\n", keys_held(), key_ptt(), key_power(),
			adc_read(ADC_BATTERY), adc_read(ADC_SIDE_KEYS));
		dl_text(&t, "mic clock %lu MHz, loop gap max %lu ms\n", (unsigned long)(SystemCoreClock / 1000000u),
			(unsigned long)max_gap);
		return at + t.len;
	case DL_CMD_RESET_COUNTERS:
		L.rx_frames = L.tx_frames = 0;
		max_gap = 0;
		return put32(o, at, ms_now);
	case DL_CMD_SCREENSHOT: {
		const uint32_t total = (uint32_t)LCD_W * LCD_H * 2u;
		uint32_t off = 0, want = 0;
		if (n == 6u) {
			off = get32(r);
			want = (uint32_t)(r[4] | r[5] << 8);
		} else if (n != 0u) {
			o[0] = DL_ST_BAD_ARG;	// the packed form (format 3) isn't here: the host falls back to RGB565
			return 1;
		}
		if (n == 6u && (off >= total || want == 0u)) {
			o[0] = DL_ST_BAD_ARG;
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
	case DL_CMD_KEY: {
		if (n < 1u) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		if (r[0] == 2u) {
			return 1;	// wake: the screen is always lit
		}
		if ((int32_t)(ms_now - key_busy_until) < 0 || inj_key != 0u) {
			o[0] = DL_ST_BUSY;
			return 1;
		}
		if ((r[0] == 0u && n >= 3u) || (r[0] == 3u && n >= 4u)) {
			uint8_t a = r[1];
			if (a == 19u) {		// PTT
				uint32_t ms = r[0] == 3u ? (uint32_t)(r[2] | r[3] << 8) : INJECT_MAX_MS;
				if (r[0] == 0u && r[2] != 3u && r[2] != 4u) {
					o[0] = DL_ST_BAD_ARG;
					return 1;
				}
				ptt_set(r[0] == 3u || r[2] == 3u, ms, o);
				return 1;
			}
			uint8_t k = action_key(a);
			if (k == 0u) {
				o[0] = DL_ST_UNAVAILABLE;
				return 1;
			}
			inj_key = k;
			key_busy_until = ms_now + 120u;
			con_trace(TR_KEYS, "debug link: key %u %s injected", k, key_name(k));
			return 1;
		}
		o[0] = r[0] == 1u ? DL_ST_UNAVAILABLE : DL_ST_BAD_ARG;
		return 1;
	}
	case DL_CMD_PTT:
		if (n != 1u && n != 3u) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		return ptt_set(r[0] != 0u, n == 3u ? (uint32_t)(r[1] | r[2] << 8) : INJECT_MAX_MS, o);
	case DL_CMD_GET_LOG: {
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
		while (end < log_total && at + (end - cur) < cap) {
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
	case DL_CMD_GET_VIEW: {
		if (n < 1u || r[0] >= NSECT) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		at = put32(o, at, ms_now);
		o[at++] = r[0] + 1u < NSECT ? (uint8_t)(r[0] + 1u) : 0xFFu;
		dl_text_init(&t, (char *)o + at, cap - at);
		view(r[0], &t);
		return at + t.len;
	}
	case DL_CMD_INFO_CHIP: {
		const volatile uint8_t *usd = (const volatile uint8_t *)0x1FFFF800u;	// the option bytes, read only
		hal_chip_t chip;
		mcu_system.chip(&chip);
		at = put32(o, at, *(const volatile uint32_t *)0xE0042000u);
		at = put16(o, at, chip.flash_kb);
		for (int i = 0; i < 3; i++) {
			at = put32(o, at, chip.uid[i]);
		}
		at = put32(o, at, *(const volatile uint32_t *)0x1FFFF800u);
		o[at++] = usd[0] == 0xA5u ? 0u : 1u;		// readout protection off only with FAP 0xA5
		o[at++] = usd[0];
		at = put16(o, at, 0);
		o[at++] = 0xFF;
		o[at++] = usd[2];				// the user bits
		o[at++] = chip.family;
		return at;
	}
	case DL_CMD_READ_MEM: {
		if (n != 6u) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		uint32_t a = get32(r), k = (uint32_t)(r[4] | r[5] << 8);
		if (k == 0u || k > 1000u) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		if (!mem_ok(a, k)) {
			o[0] = DL_ST_REFUSED;
			return 1;
		}
		at = put32(o, at, a);
		mcu_system.read(a, o + at, k);
		at += k;
		return at;
	}
	case DL_CMD_REBOOT: {
		if (n != 5u) {
			o[0] = DL_ST_BAD_ARG;
			return 1;
		}
		uint8_t why = r[0] != 0u ? 2u : get32(r + 1) != uid0() ? 1u : L.ptt ? 3u : 0u;
		if (why != 0u) {
			o[0] = DL_ST_REFUSED;
		} else {
			reboot_at = ms_now + 250u;
			con_log("debug link: reboot in 250 ms");
		}
		o[1] = why;
		return 2;
	}
	case DL_CMD_CRASH:
		if (n == 1u && r[0] == 0u) {
			crash_clear();
			return 1;
		}
		if (n == 6u && r[0] == 1u) {
			if (get32(r + 2) != 0x48535243u || L.ptt) {
				o[0] = DL_ST_REFUSED;
			} else if (r[1] != 1u && r[1] != 3u) {
				o[0] = DL_ST_UNAVAILABLE;		// trap and hang only
			} else {
				crash_kind = r[1];
				crash_at = ms_now + 100u;
				con_log("debug link: crash test %u in 100 ms", r[1]);
			}
			return 1;
		}
		o[0] = DL_ST_BAD_ARG;
		return 1;
	case DL_CMD_WATCHDOG:
		if (n == 1u && r[0] == 0u) {
			max_gap = 0;
			return 1;
		}
		if (n == 6u && r[0] == 1u) {
			if (get32(r + 2) != 0x474F4457u || L.ptt) {
				o[0] = DL_ST_REFUSED;
			} else if (r[1] >= 1u && r[1] <= 3u) {
				con_log("debug link: watchdog test %u: feeds stop", r[1]);
				starving = true;
				starve_ms = ms_now;
				wdg_kind = r[1];	// 2, 3 spin from the next main-loop pass
			} else {
				o[0] = DL_ST_BAD_ARG;
			}
			return 1;
		}
		o[0] = n >= 1u && r[0] == 2u ? DL_ST_UNAVAILABLE : DL_ST_BAD_ARG;
		return 1;
	case DL_CMD_SUPPORT:
		if (n == 1u && r[0] == 0u) {
			uint32_t addr, size;
			cortexm_image(&addr, &size);
			dl_text_init(&t, (char *)o + 1, cap - 1u);
			dl_text(&t, "hw.mcu=AT32F403A\nhw.display=240x320 RGB565 (turnable), 8080 bus\nhw.board=AnyTone BT01 hand mic\n"
				"image.addr=0x%08lx\nimage.size=%lu\n", (unsigned long)addr, (unsigned long)size);
			return 1u + t.len;
		}
		if (n == 1u && r[0] == 1u) {
			if (sh_state != 2u) {
				sha_step();
			}
			dl_text_init(&t, (char *)o + 1, cap - 1u);
			if (sh_state == 2u) {
				dl_text(&t, "image.state=done\nimage.sha256=%s\n", sh_hex);
			} else {
				dl_text(&t, "image.state=pending\nimage.done=%lu\n", (unsigned long)sh_done);
			}
			return 1u + t.len;
		}
		o[0] = DL_ST_BAD_ARG;
		return 1;
	case DL_CMD_LINK_HOLD:
		return 1;		// the port is the debug link's anyway
	case DL_CMD_BT:
		if (n >= 1u && r[0] == 0u) {
			char line[64];
			unsigned k = n - 1u;
			if (k < 2u || k > 60u || r[1] != 'A' || r[2] != 'T') {
				o[0] = DL_ST_BAD_ARG;
				return 1;
			}
			for (unsigned i = 0; i < k; i++) {
				if (r[1 + i] < ' ' || r[1 + i] > '~') {
					o[0] = DL_ST_BAD_ARG;
					return 1;
				}
				line[i] = (char)r[1 + i];
			}
			line[k] = '\0';
			if (strstr(line, "BAUD") != NULL) {
				o[0] = DL_ST_BAD_ARG;
				return 1;
			}
			if (!L.module) {
				o[0] = DL_ST_UNAVAILABLE;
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
		o[0] = n >= 1u && r[0] == 2u ? DL_ST_UNAVAILABLE : DL_ST_BAD_ARG;
		return 1;
	default:
		o[0] = DL_ST_UNKNOWN_CMD;
		return 1;
	}
}
