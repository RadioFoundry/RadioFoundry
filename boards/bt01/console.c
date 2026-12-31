// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the debug console (see console.h).
//
// The boot log is a ring that keeps the latest lines whether or not a computer is there (a drive's link and audio
// events); it is sent when someone types on the port and on "log", and the debug link reads it (dlink.c)
#include <stdarg.h>
#include <string.h>
#include "pins.h"
#include "crash/crash.h"
#include "debuglink/dl_fmt.h"
#include "usb/usb_device.h"
#include "hw.h"
#include "keys.h"
#include "link.h"
#include "console.h"
#include "dlink.h"
#include "settings.h"

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif
#ifndef RFOUNDRY_RELEASE
#define RFOUNDRY_RELEASE ""
#endif
#ifndef RFOUNDRY_GIT_DATE
#define RFOUNDRY_GIT_DATE ""
#endif

const char *con_version(void)
{
	return RFOUNDRY_RELEASE[0] != '\0' ? RFOUNDRY_RELEASE : RFOUNDRY_GIT;
}

const char *con_built(void)
{
	return RFOUNDRY_GIT_DATE;
}

static const char *const stage_name[ST_N] = {
	"screen set up", "start screen drawn", "link started", "USB started", "main loop", "BT module answered",
	"radio answered", "synced with the radio", "turning off",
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
static bool text_mode;		// someone typed: text output on (a debug link client alone gets frames only)
static uint32_t dropped;

static void out(const char *s, unsigned n)
{
	if (text_mode) {
		dropped += n - (uint32_t)usb_cdc_stream.write((const uint8_t *)s, n);
	}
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
	size_t n = dl_vfmt(b, sizeof b, fmt, ap);
	va_end(ap);
	out(b, (unsigned)n);
}

// ---- lines: "[  12.345] text" ----
static void vline(bool keep, const char *fmt, va_list ap)
{
	char b[200];
	uint32_t t = ms_now;
	size_t n = dl_fmt(b, sizeof b, "[%4lu.%03lu] ", (unsigned long)(t / 1000u), (unsigned long)(t % 1000u));
	n += dl_vfmt(b + n, sizeof b - n - 2u, fmt, ap);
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
	char b[120] = "";
	if (fmt != NULL) {
		va_list ap;
		va_start(ap, fmt);
		dl_vfmt(b, sizeof b, fmt, ap);
		va_end(ap);
	}
	con_log("%s%s%s", st < ST_N ? stage_name[st] : "?", b[0] != '\0' ? ": " : "", b);
}

static uint8_t trace;

uint8_t con_get_trace(void)
{
	return trace;
}

static uint32_t at_until;

bool con_tracing(unsigned kind)
{
	return (trace & kind) != 0u || (text_mode && kind == TR_AT && (int32_t)(ms_now - at_until) < 0);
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

// ---- start-up: why, and what the previous run left (core/crash) ----
static void print_prev(void (*p)(const char *, ...), const char *nl)
{
	const crash_reset_t *x = crash_reset();
	const crash_record_t *r = crash_last();
	p("reset cause: %s (flags %08lx, asked for: %s), start %lu since power-on, the run before lasted %lu.%03lu s%s",
	  crash_reset_name(x->cause), (unsigned long)x->flags, crash_why_name(x->why), (unsigned long)x->warm + 1u,
	  (unsigned long)(x->uptime_ms / 1000u), (unsigned long)(x->uptime_ms % 1000u), nl);
	if (r == NULL) {
		p("no crash recorded%s", nl);
		return;
	}
	p("CRASH kept: kind %u, cause %lu, PC %08lx LR %08lx xPSR %08lx SP %08lx%s", r->kind, (unsigned long)r->cause,
	  (unsigned long)r->pc, (unsigned long)r->lr, (unsigned long)r->psr, (unsigned long)r->sp, nl);
	p("  CFSR %08lx HFSR %08lx MMFAR %08lx BFAR %08lx%s", (unsigned long)r->status[0], (unsigned long)r->status[1],
	  (unsigned long)r->status[2], (unsigned long)r->status[3], nl);
}

void con_init(void)
{
	con_log("RadioFoundry BT01 %s, %s", con_version(), con_built());
	print_prev(con_log, "");
}

// ---- commands ----
static char line[96];
static uint8_t ln;
static bool keys_mon;
static bool prompt_due;

static const char *const state_name[] = {"starting the BT module", "looking for the radio", "syncing", "running"};

static void cmd_help(void)
{
	outs("Commands:\r\n"
	     "  help            this list\r\n"
	     "  ver             build, date, program size, chip ID\r\n"
	     "  status          uptime, clock, reset cause, link, keys, ADC readings\r\n"
	     "  log             the boot log (kept in RAM since this start)\r\n"
	     "  fault           what the previous run left (why it ended, crash registers)\r\n"
	     "  trace           trace state; trace on|off (all), trace at|link|keys [on|off]\r\n"
	     "  at <text>       send a line to the Bluetooth module (AT added if missing), show its replies\r\n"
	     "  keys            live key monitor until you press Enter\r\n"
	     "  update          how to get into the mic's update mode\r\n"
	     "  reset           restart the mic's chip (held keys then count, as at power-on)\r\n"
	     "  off             turn the mic off (release the power latch)\r\n");
}

static void cmd_ver(void)
{
	hal_chip_t c;
	mcu_system.chip(&c);
	outf("RadioFoundry BT01 %s, %s\r\n", con_version(), con_built());
	outf("unique ID %08lX%08lX%08lX, flash %u KB\r\n", (unsigned long)c.uid[0], (unsigned long)c.uid[1],
	     (unsigned long)c.uid[2], (unsigned)c.flash_kb);
}

static void cmd_status(void)
{
	uint32_t t = ms_now;
	outf("uptime %lu.%03lu s, clock %lu MHz%s\r\n", (unsigned long)(t / 1000u), (unsigned long)(t % 1000u),
	     (unsigned long)(SystemCoreClock / 1000000u),
	     SystemCoreClock == BT01_CORE_HZ ? "" : " (internal: crystal or PLL failed)");
	outf("link: %s, port %s, BT module %s%s%s, Bluetooth %s\r\n", L.state < 4u ? state_name[L.state] : "?",
	     L.port == PORT_BT ? "Bluetooth" : L.port == PORT_CABLE ? "cable" : "none",
	     L.module ? "answered " : "silent", L.module ? L.module_ver : "", "", link_bt_conn ? "connected" : "not connected");
	outf("radio: version \"%s\", frames in %lu out %lu, sync %u/%u, PTT %s\r\n", L.radio_ver,
	     (unsigned long)L.rx_frames, (unsigned long)L.tx_frames, L.sync_done, L.sync_total, L.ptt ? "sent DOWN" : "up");
	outf("keys: held %u %s, PTT %s, power key %s\r\n", keys_held(), key_name(keys_held()),
	     key_ptt() ? "down" : "up", key_power() ? "down" : "up");
	outf("ADC raw (0-4095): battery %u, side keys %u\r\n", adc_read(ADC_BATTERY), adc_read(ADC_SIDE_KEYS));
	outf("console output dropped %lu bytes; trace %s%s%s%s\r\n", (unsigned long)dropped, trace == 0u ? "off" : "",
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
	dl_fmt(b, sizeof b, "%s%s", has ? "" : "AT", arg);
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
	     "If the mic ever hangs with the screen dark, the watchdog restarts it within ~5 s; holding PTT + PF3\r\n"
	     "+ power through that restart reaches update mode too.\r\n");
}

static void send_log(void)
{
	outs("---- boot log ----\r\n");
	for (uint32_t i = log_total > LOGN ? log_total - LOGN : 0u; i < log_total;) {
		char b[64];
		unsigned n = 0;
		while (n < sizeof b && i < log_total) {
			b[n++] = logr[i++ % LOGN];
		}
		out(b, n);
		wdg_kick();
	}
	outs("---- end of log ----\r\n");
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
		send_log();
	} else if (strcmp(s, "fault") == 0) {
		print_prev(outf, "\r\n");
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
		delay_ms(50);		// on its way first
		settings_flush();
		sys_reset(CRASH_WHY_DEBUGLINK);
	} else if (strcmp(s, "off") == 0) {
		outs("Turning off. On USB power the chip keeps running until unplugged (power key restarts it)\r\n");
		delay_ms(50);		// on its way first
		power_off(false);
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
			outf("key %2u %s  PTT %s  power %s  side ADC %u\r\n", k, k != 0u ? key_name(k) : "-",
			     p ? "DOWN" : "up", w ? "DOWN" : "up", adc_read(ADC_SIDE_KEYS));
		} else {
			con_trace(TR_KEYS, "key %u %s, PTT %s, power %s", k, k != 0u ? key_name(k) : "-", p ? "down" : "up",
				  w ? "down" : "up");
		}
		m_key = k;
		m_ptt = p;
		m_pwr = w;
	}
}

static void typed(char c)
{
	if (!text_mode) {			// text output on, the greeting and the log first
		text_mode = true;
		outf("\r\n== RadioFoundry BT01 %s. Type help. ==\r\n", con_version());
		send_log();
		prompt_due = true;
	}
	if (keys_mon) {
		keys_mon = false;
		outs("key monitor off\r\n");
		prompt_due = true;
		return;
	}
	if (c == '\r' || c == '\n') {
		if (c == '\n' && ln == 0u) {
			return;		// the LF of a CR LF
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

static bool w_usb;

void con_poll(void)
{
	watch_link();
	bool usb = usb_ready();
	if (usb != w_usb) {
		w_usb = usb;
		con_log("USB: computer %s", usb ? "connected" : "gone");
		if (!usb) {
			text_mode = false;
			keys_mon = false;
			ln = 0;
		}
	}
	key_watch();
	uint8_t b[64];
	size_t n = usb_cdc_stream.read(b, sizeof b);
	for (size_t i = 0; i < n;) {
		size_t took = dl_feed(b + i, n - i);	// a debug link frame (A5 5A ...)
		if (took != 0u) {
			i += took;
			text_mode = false;	// a client of frames: no text output from here
		} else {
			typed((char)b[i++]);
		}
	}
	if (prompt_due) {
		prompt_due = false;
		outs("> ");
	}
}
