// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the debug console (see console.h).
//
// Output never waits: lines go into a 1 KB queue that the USB interrupt empties; with the PC not reading, what doesn't
// fit is dropped (and counted). The boot log is a separate 2 KB ring that keeps the latest lines whether or not a PC
// is there (4 KB: a drive's link and audio events); it's sent when the PC opens the port and on "log".
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "hw.h"
#include "keys.h"
#include "link.h"
#include "console.h"
#include "usbdump.h"
#include "dlink.h"

#define CRM_CTRLSTS	REG32(0x40021024u)

__attribute__((section(".noinit"))) noinit_t noinit;
noinit_t con_prev;			// what the previous run left, copied at start
#define prev con_prev
uint32_t con_rst_flags, con_boot_no;
#define rst_flags con_rst_flags
#define boot_no con_boot_no

static const char *const stage_name[ST_N] = {
	"reset", "watchdog started", "clock set", "power latched", "SysTick started", "pins/ADC/UARTs set",
	"screen set up", "start screen drawn", "link started", "USB started", "main loop",
	"BT module answered", "radio answered", "synced with the radio", "turning off",
};

// ---- the boot log ring ----
#define LOGN CON_LOG_RING
static char logr[LOGN];
uint32_t log_total;		// bytes ever written; the ring holds the last LOGN

static void log_put(const char *s, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		logr[log_total++ % LOGN] = s[i];
	}
}

// ---- output to the PC ----
#define TXN 2048u		// a whole debug link reply (1032 bytes) fits
static uint8_t txq[TXN];
static volatile uint16_t tx_head, tx_tail;	// head: written here; tail: taken by the USB interrupt
static volatile bool usb_open, open_ev;
static bool text_mode;		// someone typed: text output on (a debug link client alone gets frames only)
static uint32_t dropped;
static uint32_t replay_at, replay_end;		// "log": the part of the ring still to send
static bool replaying;

static unsigned tx_free(void)
{
	return (unsigned)(TXN - 1u - (uint16_t)(tx_head - tx_tail) % TXN);
}

static void out(const char *s, unsigned n)
{
	if (!usb_open || !text_mode) {
		return;
	}
	if (n > tx_free()) {
		dropped += n;
		return;
	}
	uint16_t h = tx_head;
	for (unsigned i = 0; i < n; i++) {
		txq[h] = (uint8_t)s[i];
		h = (uint16_t)((h + 1u) % TXN);
	}
	tx_head = h;
}

// A debug link frame: waits (up to 300 ms, USB kept going) for room, as a reply must go out whole
void con_out_bin(const uint8_t *b, unsigned n)
{
	for (uint32_t t0 = ms_now; n > tx_free() && ms_now - t0 < 300u;) {
		usb_poll();
		wdg_kick();
	}
	if (!usb_ready() || n > tx_free()) {
		dropped += n;
		return;
	}
	uint16_t h = tx_head;
	for (unsigned i = 0; i < n; i++) {
		txq[h] = b[i];
		h = (uint16_t)((h + 1u) % TXN);
	}
	tx_head = h;
}

char con_log_byte(uint32_t at)
{
	return logr[at % LOGN];
}

void con_text_off(void)
{
	text_mode = false;
}

static void outs(const char *s)
{
	out(s, (unsigned)strlen(s));
}

static void outf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void outf(const char *fmt, ...)
{
	char b[200];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof b - 1) {
		n = (int)sizeof b - 1;
	}
	if (n > 0) {
		out(b, (unsigned)n);
	}
}

unsigned con_usb_take(uint8_t *b, unsigned max)
{
	unsigned n = 0;
	uint16_t t = tx_tail;
	while (n < max && t != tx_head) {
		b[n++] = txq[t];
		t = (uint16_t)((t + 1u) % TXN);
	}
	tx_tail = t;
	return n;
}

bool con_usb_pending(void)
{
	return tx_head != tx_tail;
}

void con_usb_open(bool open)
{
	if (open && !usb_open) {
		open_ev = true;
	}
	usb_open = open;
	if (!open) {
		tx_tail = tx_head;	// unsent output dropped
	}
}

// ---- lines: "[  12.345] text" ----
static void vline(bool keep, const char *fmt, va_list ap)
{
	char b[200];
	uint32_t t = ms_now;
	int k = snprintf(b, sizeof b, "[%4lu.%03lu] ", (unsigned long)(t / 1000u), (unsigned long)(t % 1000u));
	int n = vsnprintf(b + k, sizeof b - (unsigned)k - 2u, fmt, ap);
	if (n > (int)(sizeof b - (unsigned)k - 3u)) {
		n = (int)(sizeof b - (unsigned)k - 3u);
	}
	n += k;
	b[n++] = '\r';
	b[n++] = '\n';
	if (keep) {
		log_put(b, (unsigned)n);
	}
	out(b, (unsigned)n);
}

void con_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vline(true, fmt, ap);
	va_end(ap);
}

void con_stage(unsigned st, const char *fmt, ...)
{
	noinit.stage = st;
	char b[120];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	con_log("%s%s%s", st < ST_N ? stage_name[st] : "?", b[0] != '\0' ? ": " : "", b);
}

static uint8_t trace;

void con_set_trace(uint8_t t)
{
	trace = t;
}

uint8_t con_get_trace(void)
{
	return trace;
}
static uint32_t at_until;

bool con_tracing(unsigned kind)
{
	return (trace & kind) != 0u || (usb_open && text_mode && kind == TR_AT && (int32_t)(ms_now - at_until) < 0);
}

void con_trace(unsigned kind, const char *fmt, ...)
{
	if (!con_tracing(kind)) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	vline((trace & kind) != 0u, fmt, ap);
	va_end(ap);
}

void con_hex(unsigned kind, const char *what, const uint8_t *p, unsigned n)
{
	if (!con_tracing(kind)) {
		return;
	}
	char b[3 * 40 + 8];
	unsigned k = 0, m = n > 40u ? 40u : n;
	static const char hx[] = "0123456789ABCDEF";
	for (unsigned i = 0; i < m; i++) {
		b[k++] = hx[p[i] >> 4];
		b[k++] = hx[p[i] & 15u];
		b[k++] = ' ';
	}
	if (m < n) {
		memcpy(b + k, "...", 3);
		k += 3;
	}
	b[k] = '\0';
	con_trace(kind, "%s %u: %s", what, n, b);
}

// ---- start-up: reset cause, the previous run ----
void con_reset_cause(char *b, unsigned n)
{
	static const char *const f[] = {"pin (NRST)", "power-on", "software", "watchdog", "window watchdog", "low-power"};
	b[0] = '\0';
	for (unsigned i = 0; i < 6u; i++) {
		if ((rst_flags & (1u << (26u + i))) != 0u) {
			unsigned l = (unsigned)strlen(b);
			snprintf(b + l, n - l, "%s%s", l != 0u ? " + " : "", f[i]);
		}
	}
	if (b[0] == '\0') {
		snprintf(b, n, "none flagged");
	}
}

static void print_prev(bool keep)
{
	void (*p)(const char *, ...) = keep ? con_log : outf;
	if (prev.magic != NOINIT_MAGIC) {
		p("previous run: none recorded (first start since power-on)%s", keep ? "" : "\r\n");
		return;
	}
	p("previous run: reached \"%s\", up %lu.%03lu s%s", prev.stage < ST_N ? stage_name[prev.stage] : "?",
	  (unsigned long)(prev.up_ms / 1000u), (unsigned long)(prev.up_ms % 1000u), keep ? "" : "\r\n");
	if (prev.fmagic == FAULT_MAGIC) {
		p("previous run CRASHED: exception %lu, PC %08lX LR %08lX xPSR %08lX SP %08lX%s", (unsigned long)prev.exc,
		  (unsigned long)prev.pc, (unsigned long)prev.lr, (unsigned long)prev.psr, (unsigned long)prev.sp,
		  keep ? "" : "\r\n");
		p("  CFSR %08lX HFSR %08lX BFAR %08lX MMFAR %08lX%s", (unsigned long)prev.cfsr, (unsigned long)prev.hfsr,
		  (unsigned long)prev.bfar, (unsigned long)prev.mmfar, keep ? "" : "\r\n");
	} else if (keep) {
		p("previous run: no crash recorded");
	}
}

void con_init(void)
{
	rst_flags = CRM_CTRLSTS;
	CRM_CTRLSTS |= 1u << 24;		// flags cleared for the next start
	if (noinit.magic == NOINIT_MAGIC) {
		prev = noinit;
	} else {
		memset(&noinit, 0, sizeof noinit);
		noinit.magic = NOINIT_MAGIC;
	}
	noinit.boots++;
	boot_no = noinit.boots;
	noinit.fmagic = 0;
	noinit.stage = ST_RESET;
	noinit.up_ms = 0;
	char rc[80];
	con_reset_cause(rc, sizeof rc);
	con_log("RadioFoundry BT01 test firmware, Alpha %d (%s %s)", BUILD_NO, __DATE__, __TIME__);
	con_log("reset cause: %s (CTRLSTS %08lX), start %lu since power-on", rc, (unsigned long)rst_flags,
		(unsigned long)boot_no);
	print_prev(true);
}

// ---- commands ----
static char line[96];
static uint8_t ln;
static volatile uint8_t rxq[256];
static volatile uint8_t rx_head, rx_tail;
static bool keys_mon;
static bool prompt_due;

void con_usb_rx(const uint8_t *d, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		uint8_t h = (uint8_t)((rx_head + 1u) % sizeof rxq);
		if (h == rx_tail) {
			return;
		}
		rxq[rx_head] = d[i];
		rx_head = h;
	}
	if (!usb_open) {			// a terminal or client that never sets DTR: sending opens it
		usb_open = true;
	}
}

static const char *const state_name[] = {"starting the BT module", "looking for the radio", "syncing", "running"};

static void cmd_help(void)
{
	outs("Commands:\r\n"
	     "  help            this list\r\n"
	     "  ver             build, date, program size, chip ID\r\n"
	     "  status          uptime, clock, reset cause, link, keys, ADC readings\r\n"
	     "  log             the boot log (kept in RAM since this start)\r\n"
	     "  fault           what the previous run left (stage reached, crash registers)\r\n"
	     "  trace           trace state; trace on|off (all), trace at|link|keys [on|off]\r\n"
	     "  at <text>       send a line to the Bluetooth module (AT added if missing), show its replies\r\n"
	     "  keys            live key monitor until you press Enter\r\n"
	     "  update          how to get into the mic's update mode\r\n"
	     "  reset           restart the mic's chip (held keys then count, as at power-on)\r\n"
	     "  off             turn the mic off (release the power latch)\r\n"
	     "  dump, ack <crc> the bootloader copy (used by dump_bootloader.py)\r\n");
}

static void cmd_ver(void)
{
	extern uint32_t _sidata, _sdata, _edata;
	uint32_t cdd = (uint32_t)&_sidata - 0x08004000u + (uint32_t)((char *)&_edata - (char *)&_sdata);
	const volatile uint32_t *uid = (const volatile uint32_t *)0x1FFFF7E8u;
	outf("RadioFoundry BT01 test firmware, Alpha %d, built %s %s\r\n", BUILD_NO, __DATE__, __TIME__);
	outf("program %lu bytes at 0x08004000 (the 16 KB startup program below it is never written)\r\n",
	     (unsigned long)cdd);
	outf("chip ID %08lX, unique ID %08lX%08lX%08lX, flash %u KB\r\n", (unsigned long)REG32(0xE0042000u),
	     (unsigned long)uid[0], (unsigned long)uid[1], (unsigned long)uid[2],
	     (unsigned)(*(const volatile uint16_t *)0x1FFFF7E0u));
}

static void cmd_status(void)
{
	uint32_t t = ms_now;
	char rc[80];
	con_reset_cause(rc, sizeof rc);
	outf("uptime %lu.%03lu s, clock %lu MHz%s, SysTick %s, start %lu since power-on\r\n", (unsigned long)(t / 1000u),
	     (unsigned long)(t % 1000u), (unsigned long)(hclk_hz / 1000000u),
	     hclk_hz == 120000000u ? " (12 MHz crystal x10)" : " (internal: crystal or PLL failed)",
	     systick_ok ? "interrupt ok" : "POLLED (its interrupt never came)", (unsigned long)boot_no);
	outf("reset cause: %s (CTRLSTS %08lX)\r\n", rc, (unsigned long)rst_flags);
	outf("link: %s, port %s, BT module %s%s%s, Bluetooth %s\r\n", L.state < 4u ? state_name[L.state] : "?",
	     L.port == PORT_BT ? "Bluetooth" : L.port == PORT_CABLE ? "cable" : "none",
	     L.module ? "answered " : "silent", L.module ? L.module_ver : "", "", link_bt_conn ? "connected" : "not connected");
	outf("radio: version \"%s\", frames in %lu out %lu, sync %u/%u, PTT %s\r\n", L.radio_ver,
	     (unsigned long)L.rx_frames, (unsigned long)L.tx_frames, L.sync_done, L.sync_total, L.ptt ? "sent DOWN" : "up");
	outf("keys: held %u %s, PTT %s, power key %s\r\n", keys_held(), key_name(keys_held()),
	     key_ptt() ? "down" : "up", key_power() ? "down" : "up");
	outf("ADC raw (0-4095): PA1 %u, PC4 %u (one of these is likely the battery), PA6 side keys %u\r\n",
	     adc_read(1), adc_read(14), adc_read(6));
	outf("USB: %s; console output dropped %lu bytes; trace %s%s%s%s\r\n",
	     usb_status()[0] != '\0' ? usb_status() : "-", (unsigned long)dropped, trace == 0u ? "off" : "",
	     (trace & TR_AT) != 0u ? "at " : "", (trace & TR_LINK) != 0u ? "link " : "", (trace & TR_KEYS) != 0u ? "keys" : "");
}

static void cmd_trace(char *arg)
{
	char *v = strchr(arg, ' ');
	if (v != NULL) {
		*v++ = '\0';
	}
	uint8_t bit = 0;
	if (strcmp(arg, "on") == 0 || strcmp(arg, "all") == 0) {
		trace = TR_AT | TR_LINK | TR_KEYS;
	} else if (strcmp(arg, "off") == 0) {
		trace = 0;
	} else if (strcmp(arg, "at") == 0) {
		bit = TR_AT;
	} else if (strcmp(arg, "link") == 0) {
		bit = TR_LINK;
	} else if (strcmp(arg, "keys") == 0) {
		bit = TR_KEYS;
	} else if (arg[0] != '\0') {
		outs("trace: on, off, at, link or keys\r\n");
		return;
	}
	if (bit != 0u) {
		if (v != NULL && strcmp(v, "off") == 0) {
			trace = (uint8_t)(trace & ~bit);
		} else if (v != NULL && strcmp(v, "on") == 0) {
			trace = (uint8_t)(trace | bit);
		} else {
			trace = (uint8_t)(trace ^ bit);
		}
	}
	outf("trace: AT lines %s, link frames %s, keys/PTT %s\r\n", (trace & TR_AT) ? "on" : "off",
	     (trace & TR_LINK) ? "on" : "off", (trace & TR_KEYS) ? "on" : "off");
}

static void cmd_at(const char *arg)
{
	char b[80];
	bool has = (arg[0] == 'A' || arg[0] == 'a') && (arg[1] == 'T' || arg[1] == 't');
	snprintf(b, sizeof b, "%s%s", has ? "" : "AT", arg);
	link_at_raw(b);
	at_until = ms_now + 1500u;		// its replies shown for 1.5 s even with the trace off
}

static void cmd_update(void)
{
	outs("Update mode lives in the mic's own 16 KB startup program, which this firmware never writes.\r\n"
	     "To get there:\r\n"
	     "  1. Turn the mic off (hold power 1 s, or type: off).\r\n"
	     "  2. Hold PTT and PF3, then press power. The LED blinks red: update mode.\r\n"
	     "  3. In the updater: the mic's COM port, the .spi file, Download.\r\n"
	     "Untested shortcut: hold PTT + PF3 + power on the mic and type: reset\r\n"
	     "If the mic ever hangs with the screen dark, the watchdog restarts it within ~2 s; holding PTT + PF3\r\n"
	     "+ power through that restart reaches update mode too.\r\n");
}

static void flush_out(uint32_t ms)
{
	for (uint32_t t0 = ms_now; con_usb_pending() && ms_now - t0 < ms;) {
		usb_poll();
		wdg_kick();
	}
	delay_ms(20);
}

static void cmd_run(char *s)
{
	while (*s == ' ') {
		s++;
	}
	char *arg = strchr(s, ' ');
	if (arg != NULL) {
		*arg++ = '\0';
		while (*arg == ' ') {
			arg++;
		}
	} else {
		arg = s + strlen(s);
	}
	if (s[0] == '\0') {
		return;
	} else if (strcmp(s, "help") == 0 || strcmp(s, "?") == 0) {
		cmd_help();
	} else if (strcmp(s, "ver") == 0) {
		cmd_ver();
	} else if (strcmp(s, "status") == 0) {
		cmd_status();
	} else if (strcmp(s, "log") == 0) {
		replay_end = log_total;
		replay_at = log_total > LOGN ? log_total - LOGN : 0u;
		replaying = true;
		outs("---- boot log ----\r\n");
	} else if (strcmp(s, "fault") == 0) {
		print_prev(false);
	} else if (strcmp(s, "trace") == 0) {
		cmd_trace(arg);
	} else if (strcmp(s, "at") == 0) {
		if (arg[0] == '\0') {
			outs("at: give the text, e.g. at+VER?\r\n");
		} else {
			cmd_at(arg);
		}
	} else if (strcmp(s, "keys") == 0) {
		keys_mon = true;
		outs("Key monitor: press keys on the mic; Enter here to stop\r\n");
	} else if (strcmp(s, "update") == 0) {
		cmd_update();
	} else if (strcmp(s, "reset") == 0) {
		outs("Restarting\r\n");
		flush_out(200);
		sys_reset();
	} else if (strcmp(s, "off") == 0) {
		outs("Turning off. On USB power the chip keeps running until unplugged (power key restarts it)\r\n");
		flush_out(200);
		power_off(false);
	} else if (strcmp(s, "dump") == 0) {
		if (!usb_dump_start()) {
			outs("dump: busy\r\n");
		}
		return;			// no prompt: the binary stream follows
	} else if (strcmp(s, "ack") == 0) {
		usb_dump_ack(arg);
		outf("%s\r\n", usb_status());
	} else {
		outf("unknown: %s (type help)\r\n", s);
	}
	prompt_due = true;
}

// ---- the main-loop part ----
static uint8_t w_state = 0xFF, w_module, w_conn;
static int8_t w_port = -2;

static void watch_link(void)
{
	if (L.module != w_module) {
		w_module = L.module;
		if (L.module) {
			con_stage(ST_MODULE, "%s", L.module_ver);
		}
	}
	if (L.state != w_state) {
		if (w_state == L_MODULE && L.state == L_HELLO && !L.module) {
			con_log("no BT module answer: cable only");
		} else if (w_state != 0xFFu && w_state >= L_SYNC && L.state <= L_HELLO) {
			con_log("link lost: looking for the radio again");
		}
		if (L.state == L_RUN) {
			con_stage(ST_RUN, "radio version \"%s\"", L.radio_ver);
		}
		w_state = L.state;
	}
	if (L.port != w_port) {
		w_port = (int8_t)L.port;
		if (L.port >= 0) {
			con_stage(ST_RADIO, "on the %s", L.port == PORT_BT ? "Bluetooth link" : "cable");
		}
	}
	if (link_bt_conn != w_conn) {
		w_conn = link_bt_conn;
		con_log("Bluetooth %s", link_bt_conn ? "connected (+CONN)" : "disconnected (+DISC)");
	}
}

static uint8_t m_key = 0xFF, m_ptt = 0xFF, m_pwr = 0xFF;
static uint32_t m_ms;

static void key_watch(void)
{
	if (!keys_mon && !con_tracing(TR_KEYS)) {
		m_key = m_ptt = m_pwr = 0xFF;
		return;
	}
	if ((int32_t)(ms_now - m_ms) < 0) {
		return;
	}
	m_ms = ms_now + 20u;
	uint8_t k = keys_held(), p = key_ptt(), w = key_power();
	if (k != m_key || p != m_ptt || w != m_pwr) {
		if (keys_mon) {
			outf("key %2u %-5s  PTT %-4s  power %-4s  side ADC %u\r\n", k, k != 0u ? key_name(k) : "-",
			     p ? "DOWN" : "up", w ? "DOWN" : "up", adc_read(6));
		} else {
			con_trace(TR_KEYS, "key %u %s, PTT %s, power %s", k, k != 0u ? key_name(k) : "-", p ? "down" : "up",
				  w ? "down" : "up");
		}
		m_key = k;
		m_ptt = p;
		m_pwr = w;
	}
}

static unsigned w_usb = 99;

void con_poll(void)
{
	noinit.up_ms = ms_now;
	watch_link();
	if (usb_stage() != w_usb) {
		w_usb = usb_stage();
		con_log("%s", usb_status());
	}
	if (open_ev && text_mode) {
		open_ev = false;
		outf("\r\n== RadioFoundry BT01 mic, Alpha %d. Type help. ==\r\n", BUILD_NO);
		replay_end = log_total;
		replay_at = log_total > LOGN ? log_total - LOGN : 0u;
		replaying = true;
	}
	if (replaying && !usb_dump_busy()) {
		if (log_total > LOGN && replay_at < log_total - LOGN) {
			replay_at = log_total - LOGN;	// overwritten meanwhile: from the oldest still there
		}
		while (replay_at < replay_end && tx_free() > 64u) {
			char b[64];
			unsigned n = 0;
			while (n < sizeof b && replay_at < replay_end) {
				b[n++] = logr[replay_at++ % LOGN];
			}
			out(b, n);
		}
		if (replay_at >= replay_end) {
			replaying = false;
			outs("---- end of log ----\r\n");
			prompt_due = true;
		}
	}
	key_watch();
	while (rx_tail != rx_head && !usb_dump_busy()) {
		char c = (char)rxq[rx_tail];
		rx_tail = (uint8_t)((rx_tail + 1u) % sizeof rxq);
		if (dl_feed((uint8_t)c)) {		// a debug link frame (A5 5A ...)
			continue;
		}
		if (!text_mode) {			// typing: text output on, the greeting and the log first
			text_mode = true;
			open_ev = true;
			rx_tail = (uint8_t)(rx_tail - 1u);	// this byte again on the next pass, after the greeting
			break;
		}
		if (keys_mon) {
			keys_mon = false;
			outs("key monitor off\r\n");
			prompt_due = true;
			continue;
		}
		if (c == '\r' || c == '\n') {
			if (c == '\n' && ln == 0u) {
				continue;	// the LF of a CR LF
			}
			outs("\r\n");
			line[ln] = '\0';
			ln = 0;
			cmd_run(line);
		} else if (c == 8 || c == 127) {
			if (ln > 0u) {
				ln--;
				outs("\b \b");
			}
		} else if (c >= ' ' && ln < sizeof line - 1u) {
			line[ln++] = c;
			out(&c, 1);
		}
	}
	if (prompt_due && !replaying) {
		prompt_due = false;
		outs("> ");
	}
}
