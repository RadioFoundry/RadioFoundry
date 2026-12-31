// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UI host simulator (ui_sim.h). Everything core/ui needs from the firmware is simulated here: the board
// descriptor, hal_millis, the radio core (radio_get_view / radio_req_*), the codeplug, the host link and the
// services other packages own (ui_svc.h; the settings store is the weak one from ui_svc_stub.c).
//
// Script tokens (separated by spaces):
//   up down left right ok back quick ctx 0..9 tt mon user1..user4 emerg enc+ enc-   a short press (counted);
//   powerkey zone+ zone- scankey skipkey monkey splitkey lockkey cbkey homekey dualkey abkey: what a reassigned side key sends
//   long:<key>          a long press (counted)
//   ptt / ptt:<ms>      PTT pressed for 1 s / ms (counted); pttdown ... pttup holds it
//   mondown ... monup   the monitor key held (FM: the squelch held open)
//   datatx / dataend    DMR data goes out without PTT (ARS, SMS, IP): the view says TX; it ends
//   aprstx / aprsend    an APRS RF beacon keys the transmitter / returns to the selected channel
//   dtmf:<digits>       during TX: the radio core has sent these DTMF digits (the TX screen's DTMF line)
//   wait:<ms>           time passes
//   reboot              power off and on: the screens start over, the settings stay
//   receivers:2         a receiver per dual watch channel; rxa:/rxb:<src>,<dst>,g|p a call on A's / B's own,
//                       rxaend / rxbend its end
//   tune:a|b            dual watch: the receiver moves to channel A or B (a call there holds it)
//   hop:a|b             the same just before the next key, with no UI pass between: the key reads the view as the
//                       radio left it
//   busy:a|b|none       dual watch: the radio's mark for a signal found on A / B in the wait after a call
//   dlpos:<n>           another task (the debug link) asks the radio for position n of the zone
//   dldual:<n>          the debug link's scan dual: the radio watches the channel it is on (A) and position n
//   dlstop              the debug link's scan stop (dual watch: ends on the selected channel, view.dual_stops)
//   dlsel:a|b           the debug link selects A or B of the dual watch (view.dual_sel); no UI tick after it
//   cpwrite, cpdel:<n>, zonesize:<z>,<n>   the codeplug is written: channel 40 first in zone 0, channel n deleted,
//                       zone z cut to n channels
//   chbad:<n>           channel n stays in its zone, but its record can't be read
//   zonejob:<z>         another task (an import) deletes zone z (0-based) through the zone storage job
//   fmrx / fmrxend      an FM signal opens / closes the squelch
//   p25rx:<src>,<dst>[,u|e|o]   a P25 call (CONFIG_P25 builds): u a unit call, e encrypted, o another talk group
//                       (both not played); p25rxend ends it
//   nxdnrx:<src>,<dst>[,e|p]    an NXDN call: e scrambled and muted, p scrambled and played
//   ysfrx:<call>,<dgid>[,w|o|v|d|e] a YSF call: w VW, e our own echoed, o another DG-ID (not played), v not DN voice (not played), d a data
//                               transmission (room data: shown, no voice)
//   ysfgps:<m>,<bearing>        the YSF caller's position is known: how far, which way
//   ysftxgps:on|nofix|off       our position in our DN calls: on with a position, on without one, off
//   ysfend                      the YSF call heard ends
//   chsq:<n>,<level>    channel n's own squelch level (0 = current), for the next time it is loaded
//   chkind:<n>,p25|p25tr|nxdn|aes|ysf|m17[,<name>]  a stored tagged channel (0 = current; p25tr a trunked P25 one), with an
//                       optional name (_ = space)
//   chcode:<n>,<code>   that channel's code: a P25 one's NAC (hex), an NXDN one's RAN (at 4800 bit/s), a YSF one's
//                       DG-ID, both ways
//   p25t:<state>[,<tg>[,<reg>[,<tx>[,<why>[,<p2>]]]]]  the channel on view is a trunked P25 one (CONFIG_P25_TRUNK
//                       builds), its follower in state 1 finding the system, 2 on the control channel, 3 following
//                       talk group tg; reg the registration state (p25_reg_t, 8 blocked); tx 1 turns the transmit side
//                       on; why a PTT the radio just refused, for that reason (RADIO_TRUNK_WHY_*, 11 blocked); p2 the
//                       Phase 2 state (RADIO_P25_P2_*): 1 a wanted call just skipped, 3 skipped for want of a codec
//   rx:<src>,<dst>,g|p[,name]   a DMR call starts (g = group, p = private to us); rxend ends it
//   call:<src>,<dst>,g|p        a 2 s call, then 1 s of quiet
//   m17messages         enable the M17 packet receive capability
//   m17nopacket         turn that capability off again (a message can already be in the inbox)
//   nosms               disable DMR SMS capability
//   m17txfit            the selected M17 channel can transmit packets
//   m17notx             that transmit fit is off (receive only)
//   m17rxonly           the channel itself is receive-only
//   m17nocall           no M17 callsign can be resolved
//   m17slot             the next M17 send finds the transmitter busy and is not queued
//   m17result:<reason>  complete a queued M17 send: sent, busy, refused, failed, context,
//                       address, fit, guard or timeout. sent is on air, not delivered
//   m17msg:<call>,<text>,<cut>  receive an M17 message (_ = space; cut = 0 or 1)
//   msg:<src>,<text>    a text message arrives (_ = space); alert:<src>; emergency:<src>; privcall:<src>
//                       (each also <src>,<name>: the station's name, _ = space, for one not in the contacts)
//   zoneoffer:<src>[,c] another radio offers its zone "Club net" (,c: one channel); the import and sends always work
//   zoneexpire          the offer is gone (not opened in time)
//   dlmode:fm|dmr|p25   the debug link sets the mode: the channel's for now, the VFO's own in the VFO
//   dlvfo:<hz>          the debug link tunes the VFO to hz (it opens, as Find's Tune VFO)
//   chhz:<n>,<hz>       stored channel n is an FM channel on hz (the air band with "am": received in AM)
//   hotspot:on|off      the host link enters / leaves hotspot mode
//   usbnet:off|on|up    USB a serial port, a network adapter, or a network adapter the computer has brought up
//   fota:<pct>|verify|install|none   a FOTA update (CONFIG_FOTA builds): pct received, verifying, restarting to install
//   timeout             the TX timeout cuts the transmission off while PTT is still held (shows the timeout deny)
//   unlocked:on|off     the receiver's synthesizer can't lock on the frequency (view.rx_unlocked); PTT is refused
//   offband:on|off      the receive frequency is outside the radio's bands (view.rx_off_band); PTT is refused
//   tscc                a trunked site's control channel is on the frequency (dmr_call_view_t.tscc): PTT on a
//                       DMR channel is refused with TXDENY_TRUNKED_SITE, until the next reset
//   pttlocked:on|off    turns Settings > Key lock > PTT when locked on or off
//   autolock:<s>        Settings > Keys > Auto lock: s seconds, 0 off
//   battery:<pct>       the battery reads pct; offfailed: auto power off couldn't switch off
//   heat:ok|warn|halt   the radio core's over-temperature level (CONFIG_THERMAL): warn counts a warning (its banner),
//                       halt parks the radio (the overheating screen)
//   foreign             the codeplug is another firmware's: a channel write asks first (codeplug-foreign)
//   aeskeys             system 3 is a DMR AES one holding traffic keys 0 and 7 (the channel editor's AES key row)
//   datadeny:<d>[,<p>]  why the channel can't send data now: view.data_deny d, packet_deny p (default d), each none,
//                       aes_key, not_dmr or data_encrypted
//   charging:on|off     a charger is charging the battery (hal_power_t.charging)
//   nobattery           the board has no battery (CAP_NO_BATTERY), until the next reset
//   variant             the board suspects the image is for another hardware version, until the next reset
//   diaglines           the board has diagnostics lines, each wider than most screens, until the next reset
//   supply:<mv>         no battery, and the board measures its DC input, which reads mv (hal_power_t.supply_mv)
//   m17contacts         two M17 contacts in the contact table: Paddy (MM9PDY) at slot 200, GB7 hotspot (M17-M17 A) at 201
//   contacts:full       every contact number holds a talkgroup ("Long 31" ...), but every third: a list past 128
//   contacts:<n>        the same up to contact n (a list just past 128 at 220)
//   channels:full       every channel number past the 40 holds one ("Far 41" ...), but every third: a list past 128
//   color:<name>        the highlight color (sim_color_find); strip:on|off  the filled status bar (Settings > Display)
//   large:on|off        Settings > Display > Large text
//   theme:<name>        the color theme (sim_theme_find: dark, light, high_contrast, night)
//   splash              draw the boot screen (put it last: nothing redraws over it)
//   splash:loader       the same splash as the stub entry draws it, while the flashing tools have the radio
//   shot:<name>         save the screen (sim_set_shot_dir)
//   expect:<key>=<value>   check (see check()); value "*" = anything; shows=<text> / hides=<text>: a drawn
//                          text contains it / none does; markafter=<text> / nomarkafter=<text>: a mark is drawn just right of it / none is;
//                          centered=<text>: a text that contains it is centered on the screen, to a character cell;
//                          inside=<text>: a text that contains it is shown, and none such runs off the screen
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui_sim.h"
#if CONFIG_SATELLITE_TLE
#include "satellite/store.h"
#include "satellite/tracking.h"
#endif
// The board is changed at run time here (display, key map): this file defines it writable, the UI sees it const
#define board board_as_declared
#include "board.h"
#undef board
#include "hal_time.h"
#include "ui/gfx.h"
#include "ui/font.h"
#include "ui/fmt.h"
#include "ui/ui_screens.h"
#include "ui/ui_app.h"
#include "ui/ui_svc.h"
#include "ui/ui_nav.h"
#include "input/input.h"
#include "hostlink/hostlink.h"
#include "hotspot/hotspot.h"
#include "stubentry/stub_entry.h"
#include "ui/ui_svc_aprs.h"
#include "dmr/dmrDataService.h"
#include "codeplug/codeplug_tag.h"
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#include "radio/radio_p25.h"
#endif
#if CONFIG_DMR_TRUNK
#include "dmr/trunk/t3_ms.h"
static char sim_names[UI_NAME_COUNT][17];	// the codeplug's names (UI_NAME_*), below
#endif

#define TICK_MS		50
#define PRESS_MS	150
#define LONG_MS		700
#define REPLY_S		10

sim_record_t sim_rec;

static void (*fit_hook)(const char *src, const char *out);

void sim_set_fit_hook(void (*hook)(const char *src, const char *out))
{
	fit_hook = hook;
}

void gfx_fit_trace(const char *src, const char *out)
{
	sim_rec.shortened++;
	if (fit_hook != NULL)
		fit_hook(src, out);
}

// ---------------- the layout check (gfx_draw_trace) ----------------
// Each frame starts with a clear. Texts drawn since then are "live" until a box (a fill at least 2 px each way) is
// drawn over them: a box as wide as the screen is an overlay (banner, toast, hint row) and may hide whole texts, but
// not half a line; a narrower box over part of a text is a problem too. Two texts side by side with no space between
// them read as one word. Marks of 6 px or less (scroll marks, ellipsis dots) and lines (one pixel thick) are left out.

static bool worst;	// sim_worst: worst-case codeplug content
static bool sim_m17_ct;		// m17contacts: kind-6 contacts at slots SIM_M17_CT1 and +1 (m17contacts:low: the first free ones)
static uint16_t sim_m17_ct1;
static uint16_t full_contacts;	// contacts:full / :<n>: every contact number up to it used, but every third (contacts:solid: every one)
static bool full_solid;
static bool full_channels;	// channels:full: every channel number used, but every third past 40

#define LIVE_MAX	160
static struct { int x0, y0, x1, y1; char s[40]; } live[LIVE_MAX];
static int live_n;
static char issues[SIM_LAYOUT_MAX][160];
static int issue_n;

static void layout_reset(void)
{
	live_n = 0;
	issue_n = 0;
}

static void issue(const char *what, const char *s, int x, int y, int w, int h, const char *other)
{
	if (issue_n >= SIM_LAYOUT_MAX)
		return;
	char a[40], b[40];
	snprintf(a, sizeof a, "%s", s);
	snprintf(b, sizeof b, "%s", other != NULL ? other : "");
	for (char *p = a; *p; p++)
		if ((unsigned char)*p >= 0x80 || (unsigned char)*p < 0x20)
			*p = '~';
	for (char *p = b; *p; p++)
		if ((unsigned char)*p >= 0x80 || (unsigned char)*p < 0x20)
			*p = '~';
	for (int i = 0; i < issue_n; i++)
		if (strstr(issues[i], a) != NULL && strncmp(issues[i], what, strlen(what)) == 0)
			return;		// the same text, the same problem: once
	if (other != NULL)
		snprintf(issues[issue_n++], sizeof issues[0], "%s: \"%s\" at %d,%d %dx%d and \"%s\"", what, a, x, y, w, h, b);
	else
		snprintf(issues[issue_n++], sizeof issues[0], "%s: \"%s\" at %d,%d %dx%d", what, a, x, y, w, h);
}

int sim_layout_issues(char out[][160], int max)
{
	int n = issue_n < max ? issue_n : max;
	for (int i = 0; i < n; i++)
		memcpy(out[i], issues[i], sizeof issues[0]);
	return n;
}

bool sim_text_has_color(const char *text, uint16_t color)
{
	for (int i = 0; i < live_n; i++) {
		if (strstr(live[i].s, text) == NULL)
			continue;
		for (int y = live[i].y0; y < live[i].y1; y++)
			for (int x = live[i].x0; x < live[i].x1; x++)
				if (gfx_get_pixel(x, y) == color)
					return true;
	}
	return false;
}

bool sim_text_bounds(const char *text, int *x, int *y, int *w, int *h)
{
	for (int i = 0; i < live_n; i++) {
		if (strcmp(live[i].s, text) != 0)
			continue;
		*x = live[i].x0;
		*y = live[i].y0;
		*w = live[i].x1 - live[i].x0;
		*h = live[i].y1 - live[i].y0;
		return true;
	}
	return false;
}

bool sim_text_on_line(const char *text, int y)
{
	for (int i = 0; i < live_n; i++)
		if (strcmp(live[i].s, text) == 0 && live[i].y0 == y)
			return true;
	return false;
}

void gfx_draw_trace(gfx_trace_kind_t kind, int x, int y, int w, int h, const int clip[4], const char *s)
{
	int vw = gfx_width(), vh = gfx_height();
	if (kind == GFX_TRACE_CLEAR) {
		layout_reset();
		return;
	}
	// The part drawn: inside the clip rectangle
	int x0 = x > clip[0] ? x : clip[0], y0 = y > clip[1] ? y : clip[1];
	int x1 = x + w < clip[2] ? x + w : clip[2], y1 = y + h < clip[3] ? y + h : clip[3];
	if (kind == GFX_TRACE_FILL) {
		if (w < 2 || h < 2 || w * h <= 6 || x0 >= x1 || y0 >= y1)
			return;
		bool overlay = x0 <= 0 && x1 >= vw;
		for (int i = 0; i < live_n; i++) {
			if (live[i].x0 >= x1 || live[i].x1 <= x0 || live[i].y0 >= y1 || live[i].y1 <= y0)
				continue;
			// Covered: no ink of the text (a pixel unlike the cell's background, its top-left corner) is left
			// outside the box, or none is under it (only the cell's blank margin is)
			bool covers = true, touches = false;
			color_t paper = gfx_get_pixel(live[i].x0, live[i].y0);
			for (int py = live[i].y0; py < live[i].y1; py++) {
				for (int px = live[i].x0; px < live[i].x1; px++) {
					if (gfx_get_pixel(px, py) == paper)
						continue;
					bool in = px >= x0 && px < x1 && py >= y0 && py < y1;
					touches |= in;
					covers &= in;
				}
			}
			if (!touches) {
				// The box only meets the blank margin of the cell: the text stays whole, its cell ends at the box
				if (x0 <= live[i].x0 && x1 >= live[i].x1) {
					if (y0 > live[i].y0)
						live[i].y1 = y0;
					else
						live[i].y0 = y1;
				} else if (x0 > live[i].x0) {
					live[i].x1 = x0;
				} else {
					live[i].x0 = x1;
				}
				continue;
			}

			if (!covers)

				issue(overlay ? "partly under an overlay" : "box over text", live[i].s, live[i].x0, live[i].y0,
				      live[i].x1 - live[i].x0, live[i].y1 - live[i].y0, NULL);
			live[i--] = live[--live_n];	// hidden now
		}
		return;
	}
	if (w <= 0 || s == NULL || s[0] == 0)
		return;
	// Spaces at either end draw nothing: measure the ink's cells only
	size_t n = strlen(s), a = 0, e = n;
	int cw = w / (int)n;
	while (a < n && s[a] == ' ')
		a++;
	while (e > a && s[e - 1] == ' ')
		e--;
	if (a == e)
		return;
	x += (int)a * cw;
	w = (int)(e - a) * cw;
	x0 = x > clip[0] ? x : clip[0];
	x1 = x + w < clip[2] ? x + w : clip[2];
	if (x < 0 || y < 0 || x + w > vw || y + h > vh)
		issue("outside the screen", s, x, y, w, h, NULL);
	else if (x0 > x || y0 > y || x1 < x + w || y1 < y + h)
		issue("cut by its box", s, x, y, w, h, NULL);
	if (x0 >= x1 || y0 >= y1)
		return;
	// Invisible: a whole text (not one its box cuts) whose cells are one color after it is drawn, its ink the
	// color of what is under it (the high-contrast theme's white idle pill had white text)
	if (x0 == x && y0 == y && x1 == x + w && y1 == y + h) {
		color_t c0 = gfx_get_pixel(x0, y0);
		bool one = true;
		for (int py = y0; py < y1 && one; py++)
			for (int px = x0; px < x1 && one; px++)
				one = gfx_get_pixel(px, py) == c0;
		if (one)
			issue("invisible", s, x, y, w, h, NULL);
	}
	for (int i = 0; i < live_n; i++) {
		if (live[i].y0 >= y1 || live[i].y1 <= y0)
			continue;
		if (live[i].x1 == x0 || live[i].x0 == x1) {
			// Two words run together. A mark of one glyph (the temporary dot) sits next to its value on purpose,
			// and the wordmark is two colors of one word
			bool mark = e - a == 1 || live[i].s[1] == 0;
			bool wordmark = strcmp(live[i].s, "Radio") == 0 && strcmp(s + a, "Foundry") == 0;
			if (!mark && !wordmark)
				issue("no space between", s, x, y, w, h, live[i].s);
		} else if (live[i].x0 < x1 && live[i].x1 > x0) {
			issue("overlap", s, x, y, w, h, live[i].s);
		}
	}
	if (live_n < LIVE_MAX) {
		live[live_n].x0 = x0;
		live[live_n].y0 = y0;
		live[live_n].x1 = x1;
		live[live_n].y1 = y1;
		snprintf(live[live_n].s, sizeof live[0].s, "%.*s", (int)(e - a), s + a);
		live_n++;
	}
}

const sim_geom_t sim_geoms[] = {
	{ "160x120i5", 160, 120, 4, 5, 0, false, false, false },	// DM-1701: the lens hides 5 px left and right (boards/dm1701/config.mk)
	{ "160x128", 160, 128, 4, 0, 0, false, false, false },	// MD-380 / MD-UV380 / MD-9600 class
	{ "128x64", 128, 64, 1, 0, 0, false, false, false },	// GD-77 class, mono
	// DM-32UV: 16 colors, the bezel hides 10 px left and right, 5 top and bottom; FONT_BIG; a frame buffer of the
	// safe area only (boards/dm32/board.mk GFX_FB_SAFE_AREA)
	{ "240x320i10x5", 240, 320, 4, 10, 5, true, true, true },
	{ "240x320", 240, 320, 16, 0, 0, true, false, false },	// 240x320 class at full resolution, standard text size
	{ "320x240", 320, 240, 4, 0, 0, true, true, false },	// GD-88: landscape, 16 colors, the larger text as its build
	{ "220x176", 220, 176, 4, 0, 0, true, true, false },	// GD-88 with the 220x176 panel: the same build, found at start-up
};
const int sim_geom_count = sizeof sim_geoms / sizeof sim_geoms[0];

const sim_geom_t *sim_geom_find(const char *name)
{
	static sim_geom_t custom;
	for (int i = 0; i < sim_geom_count; i++)
		if (strcmp(name, sim_geoms[i].name) == 0)
			return &sim_geoms[i];
	unsigned w, h, inset = 0, inset_tb = 0;
	char tail = 0;
	int n = sscanf(name, "%ux%u%c%ux%u", &w, &h, &tail, &inset, &inset_tb);
	if (n < 2 || w < 64 || h < 48 || w > 320 || h > 320)
		return NULL;
	custom.name = name;
	custom.w = (uint16_t)w;
	custom.h = (uint16_t)h;
	custom.bpp = tail == 'm' ? 1 : 16;
	custom.inset = tail == 'i' ? (uint8_t)inset : 0;
	custom.inset_tb = tail == 'i' ? (uint8_t)(n == 5 ? inset_tb : inset) : 0;
	custom.aa = custom.bpp != 1 && w >= 220;	// as the gallery's classes
	return &custom;
}

// ---------------- the board ----------------

enum { K_GREEN, K_RED, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_STAR, K_HASH, K_0, K_9 = K_0 + 9, K_SK1, K_SK2, K_SK3,
       K_FN1, K_FN2, K_PTT, K_P1, K_P2 };

static const keymap_entry_t map_k[] = {	// DM-1701 (7.1)
	{ K_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 }, { K_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ K_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 }, { K_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ K_STAR, ACT_QUICK, ACT_QUICK, false, false, 0 }, { K_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ K_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 }, { K_0 + 1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ K_0 + 2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 }, { K_0 + 3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ K_0 + 4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 }, { K_0 + 5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ K_0 + 6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 }, { K_0 + 7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ K_0 + 8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 }, { K_0 + 9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 }, { K_SK2, ACT_AB, ACT_USER_2, false, false, 0 },
	{ K_SK3, ACT_USER_3, ACT_EMERGENCY, false, false, 0 }, { K_FN1, ACT_USER_1, ACT_USER_1, false, false, 0 },
	{ K_FN2, ACT_USER_4, ACT_USER_4, false, false, 0 }, { K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
static const keymap_entry_t map_m[] = {	// GD-77 (7.3)
	{ K_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 }, { K_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ K_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 }, { K_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ K_LEFT, ACT_NAV_LEFT, ACT_NAV_LEFT, false, true, 0 }, { K_RIGHT, ACT_NAV_RIGHT, ACT_NAV_RIGHT, false, true, 0 },
	{ K_STAR, ACT_QUICK, ACT_QUICK, false, false, 0 }, { K_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ K_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 }, { K_0 + 1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ K_0 + 2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 }, { K_0 + 3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ K_0 + 4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 }, { K_0 + 5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ K_0 + 6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 }, { K_0 + 7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ K_0 + 8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 }, { K_0 + 9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 }, { K_SK2, ACT_AB, ACT_USER_2, false, false, 0 },
	{ K_SK3, ACT_USER_3, ACT_USER_3, false, false, 0 }, { K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
static const keymap_entry_t map_v[] = {	// MD-9600 front panel + hand mic (7.4); the encoder sends ENC_STEP
	{ K_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 }, { K_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ K_P1, ACT_QUICK, ACT_QUICK, false, false, 0 }, { K_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ K_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 }, { K_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ K_STAR, ACT_QUICK, ACT_QUICK, false, false, 0 }, { K_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ K_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 }, { K_0 + 1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ K_0 + 2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 }, { K_0 + 3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ K_0 + 4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 }, { K_0 + 5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ K_0 + 6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 }, { K_0 + 7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ K_0 + 8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 }, { K_0 + 9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 }, { K_SK2, ACT_AB, ACT_USER_2, false, false, 0 },
	{ K_SK3, ACT_USER_3, ACT_USER_3, false, false, 0 }, { K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
static const keymap_entry_t map_f[] = {	// few keys (7.5): Up / Down / Select / Back, PTT
	{ K_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 }, { K_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ K_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 }, { K_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
// The MD-9600's front panel as boards/md9600/board.c maps it, the hand-mic keypad not read (7.4): Enter, Back, P1 /
// P2 as QUICK / CONTEXT, Up / Down, P3 monitor (SK1), P4 talk target (SK2), the orange key (SK3), no digits
static const keymap_entry_t map_p[] = {
	{ K_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 }, { K_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ K_P1, ACT_QUICK, ACT_QUICK, false, false, 0 }, { K_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ K_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 }, { K_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 }, { K_SK2, ACT_TALK_TARGET, ACT_USER_2, false, false, 0 },
	{ K_SK3, ACT_USER_3, ACT_USER_3, false, false, 0 }, { K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
static const keymap_entry_t map_s[] = {	// side keys only, no display to navigate: two side keys and PTT
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 }, { K_SK2, ACT_USER_1, ACT_USER_2, false, false, 0 },
	{ K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
static const uint8_t side_k[] = { K_SK1, K_SK2, K_SK3 }, side_m[] = { K_SK1, K_SK2 };	// board.side_keys
static const char *const side_names[] = { "SK1", "SK2", "SK3" };
static const char *const side_names_p[] = { "P3", "P4", "Orange" };	// the MD-9600 (boards/md9600/board.c)
static const struct {
	const keymap_entry_t *m;
	uint8_t n;
	uint32_t caps;
	const uint8_t *side;
	uint8_t side_n;
	const char *const *names;
} maps[SIM_MAP_COUNT] = {
	{ map_k, sizeof map_k / sizeof map_k[0], CAP_KEYPAD | CAP_ENCODER | CAP_DMR, side_k, 3, side_names },	// the DM-1701 has the channel knob
	{ map_m, sizeof map_m / sizeof map_m[0], CAP_KEYPAD | CAP_DMR, side_m, 2, side_names },
	{ map_v, sizeof map_v / sizeof map_v[0], CAP_KEYPAD | CAP_ENCODER | CAP_DMR, side_m, 2, side_names },
	{ map_f, sizeof map_f / sizeof map_f[0], CAP_ENCODER | CAP_DMR, NULL, 0, NULL },
	{ map_p, sizeof map_p / sizeof map_p[0], CAP_ENCODER | CAP_DMR, side_k, 3, side_names_p },
	{ map_s, sizeof map_s / sizeof map_s[0], 0, side_m, 2, side_names },
};

static void d_init(void) {}
static void d_flush(const void *fb, uint16_t y0, uint16_t y1) { (void)fb; (void)y0; (void)y1; }
static void d_flush_indexed(const void *fb, const uint16_t *pal, uint16_t y0, uint16_t y1)
{
	(void)fb; (void)pal; (void)y0; (void)y1;
}
static void d_backlight(uint8_t p) { (void)p; }
static void d_fill_insets(uint16_t c) { (void)c; }
// The backlight tests' raw hooks (CONFIG_BACKLIGHT_TEST): a 4096-count period at 7324 Hz, three rates
static uint16_t bl_raw;
static void d_backlight_raw(uint16_t v) { bl_raw = v; }
static uint16_t d_backlight_raw_get(void) { return bl_raw; }
static uint32_t d_backlight_rate(uint8_t i) { return 29296u >> (i < 3 ? i * 2 : 2); }
static hal_display_t disp = { .width = 160, .height = 120, .bpp = 16, .init = d_init, .flush = d_flush,
			      .flush_indexed = d_flush_indexed,
			      .set_backlight = d_backlight,
			      .backlight_raw_max = 4096, .set_backlight_raw = d_backlight_raw,
			      .backlight_raw = d_backlight_raw_get, .backlight_rates = 3, .backlight_rate_std = 1,
			      .set_backlight_rate = d_backlight_rate };
static uint8_t battery = 84;
static uint8_t p_battery(void) { return battery; }
static uint16_t p_supply(void) { return 13800; }	// the sim's view carries the reading (supply:<mv>)
static bool sim_charging;
static bool p_charging(void) { return sim_charging; }
static hal_power_t power = { .battery_pct = p_battery, .charging = p_charging };

// The air band receive only, as on radios that have it (docs/spec/airband-and-broadcast.md 3.2)
static const band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true },
				{ 108000000, 136000000, false } };
// "rxonly": a radio whose transmitter isn't written yet, every band receive only
static const band_t rx_only_bands[] = { { 136000000, 174000000, false }, { 400000000, 480000000, false } };
// "variant": the board suspects the image is for another hardware version (board_t.variant_mismatch)
static bool variant_mismatch_yes(void) { return true; }
// "diaglines": as long as a board's line can be (ui_draw_diag's buffer), "L00" to "L19" last on each
static bool long_diag_line(uint8_t i, char *buf, uint8_t len)
{
	if (i >= SIM_DIAG_LINES)
		return false;
	snprintf(buf, len, "%-59s L%02u", "flash EF4018 cal factory rf A and more counters to the end", i);
	return true;
}
static const char *const power_names[] = { "50mW", "250mW", "500mW", "750mW", "1W", "2W", "3W", "4W", "5W" };

static bool afsk_tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	(void)t; (void)n; (void)baud; (void)mark; (void)space; (void)level;
	return false;
}
static bool afsk_tx_busy(void) { return false; }
static void afsk_tx_stop(void) {}
// A transmit path (the APRS RF rows are live); the UI doesn't key, so it never sends
static const hal_afsk_t afsk = { .tx_start = afsk_tx_start, .tx_busy = afsk_tx_busy, .tx_stop = afsk_tx_stop };
// A vocoder with encode options (Settings > Talk & listen > Mic AGC and Mic noise reduction are live); only options()
// is called
static uint32_t v_options(void) { return VOCODER_OPT_NOISE_REDUCTION | VOCODER_OPT_TONE_FRAMES | VOCODER_OPT_AGC; }
static const hal_vocoder_t vocoder = { .options = v_options };

// A receiver that does AM (the "am" token): radio_am_channel() reads only that rx_am is there
static bool r_rx_am(uint32_t hz, radio_bw_t bw) { (void)hz; (void)bw; return true; }
static const hal_radio_t am_radio = { .rx_am = r_rx_am };

// The support info on About (docs/spec/support-info.md): an STM32F4, a small image to hash, a DMR and an RF chip
static bool s_chip(hal_chip_t *c)
{
	c->idcode = 0x10076413u;
	c->flash_kb = 1024;
	c->family = HAL_CHIP_STM32F4;
	return true;
}
static const uint8_t sim_image[4096] = { 0x52, 0x46 };
static void s_read(uint32_t addr, void *dst, size_t n) { memcpy(dst, sim_image + (addr - 0x0800C000u), n); }
static void s_image(uint32_t *addr, uint32_t *len) { *addr = 0x0800C000u; *len = sizeof sim_image; }
static const hal_system_t sim_system = { .chip = s_chip, .read = s_read, .image = s_image };
static bool s_hw_line(uint8_t i, uint8_t *role, char *buf, uint8_t len)
{
	static const char *const v[] = { "HR_C6000", "AT1846S" };
	if (i >= 2) {
		return false;
	}
	*role = i == 0 ? BOARD_HW_DMR : BOARD_HW_RF;
	snprintf(buf, len, "%s", v[i]);
	return true;
}

board_t board = {
	.name = "Simulator", .bands = bands, .band_count = 3, .power_count = 9, .power_names = power_names,
	.power_default = 4, .display = &disp, .power = &power, .afsk = &afsk, .vocoder = &vocoder,
	.system = &sim_system, .hw_line = s_hw_line,
};

static uint32_t now_ms = 1000;
uint32_t hal_millis(void) { return now_ms; }
uint32_t sim_now(void) { return now_ms; }

// Stand-ins for firmware pieces core/ui calls
static bool hotspot_on;
hostlink_mode_t hostlink_mode(void) { return hotspot_on ? HOSTLINK_HOTSPOT : HOSTLINK_IDLE; }
void hostlink_hotspot_exit(void) { hotspot_on = false; }
static bool usb_net;	// the USB personality (Tools > USB network)
static bool usb_up;	// the computer has brought the network adapter up (hal_netif_t.up)

// APRS (Tools > APRS, core/ui/ui_aprs.c): a small stand-in for the engine's view and configuration
static struct {
	bool off;		// "aprs:off": not in this build
	bool no_call;		// "aprs:nocall": no callsign anywhere
	bool message;		// "aprs:message": an unread APRS message
	bool message_read;
	uint32_t message_ms;
	bool evicted;
	bool no_speed, no_course, zero_motion, no_station_pos, same_age, empty_text, long_text;
	bool reordered;		// a packet moves the second station to the front
	bool no_pos;		// "aprs:nopos": no position of our own (no GPS fix, no fixed position)
	aprs_cfg_t cfg;
	uint32_t sent;
} aprs_sim;
static void aprs_sim_reset(void)
{
	memset(&aprs_sim, 0, sizeof aprs_sim);
	aprs_sim.cfg.region = APRS_REGION_NA;
	aprs_sim.cfg.ssid = 7;
	aprs_sim.cfg.path = APRS_PATH_WIDE1_WIDE2;
	aprs_sim.cfg.level = 50;
}
bool ui_svc_aprs_view(aprs_view_t *v)
{
	static const uint32_t hz[APRS_REGION_COUNT] = { 144390000, 144800000, 145175000, 144575000, 144640000, 144640000, 0 };
	memset(v, 0, sizeof *v);
	if (aprs_sim.off)
		return false;
	if (!aprs_sim.no_call)
		strcpy(v->call, "Q0SIM-7");
	v->block = aprs_sim.no_call ? APRS_NO_CALL : APRS_OK;
	v->freq_hz = aprs_sim.cfg.region == APRS_REGION_CUSTOM ? aprs_sim.cfg.freq_hz : hz[aprs_sim.cfg.region % APRS_REGION_COUNT];
	v->pos_valid = !aprs_sim.no_call && !aprs_sim.no_pos;
	v->pos_src = POSITION_SRC_FIXED;
	v->lat = 337000000;
	v->lon = -841000000;
	v->next_s = aprs_sim.cfg.tx_on ? 245 : 0xFFFFu;
	v->rf_sent = aprs_sim.sent;
	v->stations = 2;
	v->messages = aprs_sim.message ? 1 : 0;
	v->unread = aprs_sim.message && !aprs_sim.message_read ? 1 : 0;
	return true;
}
void ui_svc_aprs_cfg(aprs_cfg_t *c) { *c = aprs_sim.cfg; }
void ui_svc_aprs_set_cfg(const aprs_cfg_t *c) { aprs_sim.cfg = *c; }
bool ui_svc_aprs_send_now(void)
{
	if (aprs_sim.off || aprs_sim.no_call)
		return false;
	aprs_sim.sent++;
	return true;
}
uint8_t ui_svc_aprs_station_count(void) { return aprs_sim.off || aprs_sim.evicted ? 0 : 2; }
bool ui_svc_aprs_station(uint8_t i, aprs_station_t *out)
{
	static const char *const calls[] = { "Q4WABC-15", "QJ4XYZ" };	// the longest call there is, and one without a position
	if (aprs_sim.off || aprs_sim.evicted || i >= 2)
		return false;
	memset(out, 0, sizeof *out);
	i ^= aprs_sim.reordered ? 1u : 0u;
	strcpy(out->call, calls[i]);
	out->heard_ms = now_ms > 60000u * (i + 1u) ? now_ms - 60000u * (i + 1u) : 0;
	out->direct = i == 0;
	out->has_pos = i == 0 && !aprs_sim.no_station_pos;
	out->lat = 338000000;	// 14.5 km NE of our fixed position (ui_svc_aprs_view)
	out->lon = -840000000;
	out->speed_kn = aprs_sim.no_speed || i != 0 ? 0xFFFFu : aprs_sim.zero_motion ? 0 : 10;
	out->course = aprs_sim.no_course || i != 0 ? 0xFFFFu : aprs_sim.zero_motion ? 0 : 40;
	out->sym_table = i == 0 && !aprs_sim.empty_text ? '/' : 0;
	out->sym_code = i == 0 ? '>' : 0;
	out->count = 3;
	strcpy(out->text, aprs_sim.empty_text ? "" : aprs_sim.long_text ? "12345678901234567890123" :
	       i == 0 ? "On the road" : "At home");
	out->pos_ms = aprs_sim.same_age ? out->heard_ms : 0;	// the position heard at start, the packets since (heard_ms) without one
	return true;
}
bool ui_svc_aprs_station_find(const char *call, aprs_station_t *out)
{
	for (uint8_t i = 0; i < ui_svc_aprs_station_count(); i++) {
		if (ui_svc_aprs_station(i, out) && strcmp(out->call, call) == 0)
			return true;
	}
	return false;
}
// The engine's range for station 0 from our position (the sim has no aprs_fmt.c: the figures, not the math)
bool ui_svc_aprs_range(const aprs_station_t *s, uint32_t *m, uint16_t *deg)
{
	if (aprs_sim.off || aprs_sim.no_call || aprs_sim.no_pos || !s->has_pos)
		return false;
	*m = 14461;
	*deg = 40;
	return true;
}
uint8_t ui_svc_aprs_msg_count(void) { return aprs_sim.message ? 1 : 0; }
bool ui_svc_aprs_msg(uint8_t i, aprs_msg_t *out, bool read)
{
	if (i != 0 || !aprs_sim.message)
		return false;
	memset(out, 0, sizeof *out);
	strcpy(out->from, "Q4WAB-9");
	strcpy(out->text, "Hello APRS");
	out->ms = aprs_sim.message_ms;
	out->read = aprs_sim.message_read;
	if (read)
		aprs_sim.message_read = true;
	return true;
}
bool ui_svc_aprs_msg_delete(uint8_t i)
{
	if (i != 0 || !aprs_sim.message)
		return false;
	aprs_sim.message = false;
	return true;
}
bool hostlink_request_usb_network(bool network) { usb_net = network; return true; }
bool hostlink_network_mode(void) { return usb_net; }
static bool netif_up(void) { return usb_net && usb_up; }
#if CONFIG_FOTA
static uint8_t fota_sim, fota_pct;	// UI_FOTA_*
static uint32_t fota_step;
uint8_t ui_svc_fota(uint8_t *pct, uint32_t *step)
{
	*pct = fota_pct;
	*step = fota_step;
	return fota_sim;
}
#endif
static const hal_netif_t sim_netif = { .up = netif_up };
void hotspot_get_view(hotspot_view_t *v)
{
	memset(v, 0, sizeof *v);
	v->running = true;
	v->rx_hz = v->tx_hz = 438800000;
	v->cc = 1;
	v->src = 9991234;
	v->dst = 91;
	v->group = true;
	v->from_net = true;
}
uint32_t input_raw_keys(void) { return 0; }
int32_t input_encoder_total(void) { return 0; }
uint32_t input_ptt_downs(void) { return 0; }
void ui_crit_enter(void) {}
void ui_crit_exit(void) {}

// ---------------- the codeplug (tests/ux: 3 zones, 40 channels, 30 contacts, 20 talkgroups) ----------------

typedef struct { const char *name; uint32_t hz; uint8_t mode; } sim_ch_t;
static const sim_ch_t chans[40] = {
	{ "Base repeater", 146940000, RADIO_MODE_FM }, { "Valley rpt", 147060000, RADIO_MODE_FM },
	{ "COUNTY DMR", 453625000, RADIO_MODE_DMR }, { "County fire", 154250000, RADIO_MODE_FM },
	{ "Metro DMR", 444500000, RADIO_MODE_DMR }, { "Hill top", 442100000, RADIO_MODE_DMR },
	{ "North link", 443450000, RADIO_MODE_DMR }, { "Harbor", 145230000, RADIO_MODE_FM },
	{ "Airport DMR", 441000000, RADIO_MODE_DMR }, { "Lake rpt", 146820000, RADIO_MODE_FM },
	{ "Ridge DMR", 444925000, RADIO_MODE_DMR }, { "Downtown", 443000000, RADIO_MODE_DMR },
	{ "College rpt", 147300000, RADIO_MODE_FM }, { "Johnson Pk", 442500000, RADIO_MODE_DMR },
	{ "Tower DMR", 440700000, RADIO_MODE_DMR }, { "Mill rpt", 145490000, RADIO_MODE_FM },
	// Simplex (FM)
	{ "2M CALLING", 146520000, RADIO_MODE_FM }, { "70CM CALLING", 446000000, RADIO_MODE_FM },
	{ "2M SPX 1", 146550000, RADIO_MODE_FM }, { "2M SPX 2", 146580000, RADIO_MODE_FM },
	{ "70CM SPX 1", 446025000, RADIO_MODE_FM }, { "70CM SPX 2", 446225000, RADIO_MODE_FM },
	{ "MURS 1", 151820000, RADIO_MODE_FM }, { "MURS 2", 151880000, RADIO_MODE_FM },
	{ "NOAA 1", 162550000, RADIO_MODE_FM }, { "NOAA 2", 162400000, RADIO_MODE_FM },
	{ "Marine 16", 156800000, RADIO_MODE_FM }, { "SAR", 155160000, RADIO_MODE_FM },
	// Hotspots (DMR)
	{ "HS 438.8", 438800000, RADIO_MODE_DMR }, { "HS 433.5", 433500000, RADIO_MODE_DMR },
	{ "HS 430.1", 430100000, RADIO_MODE_DMR }, { "DMR SPX 1", 441000000, RADIO_MODE_DMR },
	{ "DMR SPX 2", 446500000, RADIO_MODE_DMR }, { "DMR SPX 3", 446275000, RADIO_MODE_DMR },
	{ "DMR SPX 4", 433450000, RADIO_MODE_DMR }, { "DMR SPX 5", 145510000, RADIO_MODE_DMR },
	{ "Parrot", 438800000, RADIO_MODE_DMR }, { "Brandmeister", 438800000, RADIO_MODE_DMR },
	{ "TGIF", 438800000, RADIO_MODE_DMR }, { "Local TS2", 438800000, RADIO_MODE_DMR },
};
static const struct { const char *name; uint16_t first, count; } zones[3] = {
	{ "Local repeaters", 1, 16 }, { "Simplex", 17, 12 }, { "Hotspots", 29, 12 },
};
typedef struct { const char *name; uint32_t id; uint8_t type; } sim_contact_t;
static const sim_contact_t contacts[] = {
	{ "USA", 3100, CONTACT_GROUP }, { "World", 91, CONTACT_GROUP }, { "N.Amer", 93, CONTACT_GROUP },
	{ "Mass", 3125, CONTACT_GROUP }, { "TAC 310", 310, CONTACT_GROUP }, { "Local", 9, CONTACT_GROUP },
	{ "Parrot", 9990, CONTACT_GROUP }, { "Calif", 3106, CONTACT_GROUP }, { "Texas", 3148, CONTACT_GROUP },
	{ "NY", 3136, CONTACT_GROUP }, { "TAC 311", 311, CONTACT_GROUP }, { "TAC 312", 312, CONTACT_GROUP },
	{ "SKYWARN", 3133, CONTACT_GROUP }, { "ARES", 31064, CONTACT_GROUP }, { "UK", 235, CONTACT_GROUP },
	{ "Germany", 262, CONTACT_GROUP }, { "Canada", 302, CONTACT_GROUP }, { "Mexico", 334, CONTACT_GROUP },
	{ "Main Ops", 201, CONTACT_GROUP }, { "Regional", 8, CONTACT_GROUP },
	{ "Q1ABC Joe", 9991234, CONTACT_PRIVATE }, { "Q1XYZ Jodi", 9995678, CONTACT_PRIVATE },
	{ "QD9ABC Ann", 9992222, CONTACT_PRIVATE }, { "Q9XYZ Bob", 9993333, CONTACT_PRIVATE },
	{ "Q2ABC Carl", 9994444, CONTACT_PRIVATE }, { "Q3XYZ Dana", 9996666, CONTACT_PRIVATE },
	{ "Q4WAB Eve", 9997777, CONTACT_PRIVATE }, { "Q5XYZ Fred", 9998888, CONTACT_PRIVATE },
	{ "Q6ABC Gail", 9999090, CONTACT_PRIVATE }, { "All call", 0xFFFFFF, CONTACT_ALL_CALL },
};
#define N_CONTACTS	(sizeof contacts / sizeof contacts[0])

// Worst case (sim_worst): the same channels with 16-character names, numbered 985 to 1024, on frequencies with four
// decimals and color code 15; the same contacts with 16-character names, 8-digit talkgroups and 7-digit IDs; three
// zones of 80 channels with 16-character names
static const char *const worst_ch[16] = {
	"Johnson Peak Rpt", "COUNTY FIRE DISP", "Metro DMR Wide 2", "North Link TS2 B",
	"Harbor Pilots Ch", "Airport Ops DMR1", "Lakeshore Rpt 22", "Ridge DMR Statew",
	"Downtown Tac 310", "College Rpt 147.", "Tower DMR Local9", "Mill Valley Rpt.",
	"Base Repeater 01", "Valley Repeat 02", "Hill Top DMR 003", "County Fire 0004"
};
static const char *const worst_zone[3] = { "Northeast Region", "Simplex & Call 2", "Hotspots & Links" };
static const sim_contact_t worst_contacts[] = {
	{ "North America TG", 16776415, CONTACT_GROUP }, { "Worldwide Englsh", 9100091, CONTACT_GROUP },
	{ "Christopher Wood", 9999999, CONTACT_PRIVATE }, { "Alexandra Nguyen", 9998765, CONTACT_PRIVATE },
	{ "Massachusetts St", 3125000, CONTACT_GROUP }, { "TAC 310 Tactical", 31010, CONTACT_GROUP },
};
#define N_WORST	(sizeof worst_contacts / sizeof worst_contacts[0])
#define WORST_FIRST	985u

codeplug_source_t codeplug_source(void) { return CODEPLUG_OPENFW; }

// Another firmware's codeplug ("foreign"): a channel write is held and the UI asked, as ui_svc_storage.c does
static bool sim_foreign, sim_held;
bool codeplug_foreign(void) { return sim_foreign; }

static bool sim_hold(void)
{
	if (!sim_foreign)
		return false;
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_CODEPLUG_FOREIGN;
	sim_held = ui_notify(&ev);
	return true;
}

// Start new makes the write (counted), Use anyway drops it; both make the codeplug the radio's own
bool ui_svc_codeplug_answer(uint8_t answer)
{
	if (!sim_held)
		return false;
	sim_held = false;
	if (answer == UI_CP_NEW)
		sim_rec.codeplug_writes++;
	if (answer != UI_CP_CANCEL)
		sim_foreign = false;
	return true;
}

// The settings past the stub's RAM table (UI_SET_RAM_COUNT): the firmware keeps them in the codeplug
// (ui_svc_storage.c); here they are plain values
static int32_t sim_late[UI_SET_COUNT - UI_SET_RAM_COUNT];

int32_t ui_svc_setting_get(uint8_t id)
{
	return id >= UI_SET_RAM_COUNT && id < UI_SET_COUNT ? sim_late[id - UI_SET_RAM_COUNT] : ui_svc_ram_get(id);
}

bool ui_svc_setting_set(uint8_t id, int32_t value)
{
	if (id < UI_SET_RAM_COUNT || id >= UI_SET_COUNT)
		return ui_svc_ram_set(id, value);
	if (id == UI_SET_SIG_STEP) {	// a whole step: the firmware writes one record, here its two settings
		uint32_t ev = (uint32_t)value >> 23 & 3u, k = (uint32_t)value >> 19 & 15u;
		if (ev >= 3 || k >= 10)
			return false;
		sim_late[UI_SET_SIG_HZ + 10 * ev + k - UI_SET_RAM_COUNT] = value & 0xFFF;
		sim_late[UI_SET_SIG_MS + 10 * ev + k - UI_SET_RAM_COUNT] = (value >> 12 & 0x7F) * 10;
		return true;
	}
	sim_late[id - UI_SET_RAM_COUNT] = value;
	return true;
}

// Channels the channel editor saved (ui_svc_write_channel): they shadow the built-in ones and fill numbers past 40
#define SIM_EDITS	8
static struct {
	uint16_t number;
	channel_t ch;
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF || CONFIG_M17
	bool air_set;		// saved with a block (ui_svc_write_channel_air)
	ui_air_conv_t air;
#endif
} sim_edits[SIM_EDITS];
static uint8_t n_edits;

static const channel_t *sim_edit(uint16_t number)
{
	for (uint8_t i = 0; i < n_edits; i++)
		if (sim_edits[i].number == number)
			return &sim_edits[i].ch;
	return NULL;
}

static int sim_write(uint16_t number, const channel_t *ch)
{
	uint8_t i = 0;
	while (i < n_edits && sim_edits[i].number != number)
		i++;
	if (i == SIM_EDITS)
		return -1;
	if (i == n_edits)
		n_edits++;
	sim_edits[i].number = number;
	sim_edits[i].ch = *ch;
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF || CONFIG_M17
	sim_edits[i].air_set = false;
#endif
	sim_rec.codeplug_writes++;
	return i;
}

bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from)
{
	(void)from;
	if (sim_hold())
		return sim_held;
	return sim_write(number, ch) >= 0;
}

#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF || CONFIG_M17
// The block goes with the channel: a plain channel in P25, NXDN or YSF becomes one of the kind, as the storage job makes it
bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv)
{
	(void)from;
	if (sim_hold())
		return sim_held;
	channel_t c = *ch;
	if (c.kind == CODEPLUG_KIND_NONE) {
#if CONFIG_M17
		if (c.mode == RADIO_MODE_M17)
			c.kind = CODEPLUG_KIND_M17;
		else
#endif
		c.kind = c.mode == RADIO_MODE_P25 ? CODEPLUG_KIND_P25 : c.mode == RADIO_MODE_YSF ? CODEPLUG_KIND_YSF :
			 CODEPLUG_KIND_NXDN;
		c.mode = RADIO_MODE_DMR;	// the stand-in record
	}
	int i = sim_write(number, &c);
	if (i < 0)
		return false;
	sim_edits[i].air_set = true;
	sim_edits[i].air = *conv;
	return true;
}

// The block saved with channel number, NULL: none
static const ui_air_conv_t *sim_air(uint16_t number)
{
	for (uint8_t i = 0; i < n_edits; i++)
		if (sim_edits[i].number == number && sim_edits[i].air_set)
			return &sim_edits[i].air;
	return NULL;
}
#endif

uint16_t codeplug_free_channel(void)
{
	for (uint16_t n = worst ? 1 : 41; n <= CODEPLUG_CHANNELS_MAX; n++) {
		if ((worst && n >= WORST_FIRST && n < WORST_FIRST + 40u) || (full_channels && n % 3u != 0))
			continue;
		if (sim_edit(n) == NULL)
			return n;
	}
	return 0;
}

uint16_t codeplug_channel_count(void)
{
	uint16_t top = worst || full_channels ? CODEPLUG_CHANNELS_MAX : 40;
	for (uint8_t i = 0; i < n_edits; i++)
		if (sim_edits[i].number > top)
			top = sim_edits[i].number;
	return top;
}

static uint16_t sim_ch_bad;	// chbad:N: channel N's record can't be read

bool codeplug_channel(uint16_t number, channel_t *out)
{
	if (sim_ch_bad != 0 && number == sim_ch_bad)
		return false;
	const channel_t *e = sim_edit(number);
	if (e != NULL) {
		*out = *e;
		return true;
	}
	if (full_channels && number > 40 && number <= CODEPLUG_CHANNELS_MAX) {
		// "Far 41" ...: channel 1's settings at each number, none at 42, 45, 48 ...
		if (number % 3u == 0 || !codeplug_channel(1, out))
			return false;
		snprintf(out->name, sizeof out->name, "Far %u", (unsigned)number);
		return true;
	}
	if (worst) {
		if (number < WORST_FIRST || number >= WORST_FIRST + 40u)
			return false;
		number = (uint16_t)(number - WORST_FIRST + 1u);
	}
	if (number < 1 || number > 40)
		return false;
	const sim_ch_t *c = &chans[number - 1];
	memset(out, 0, sizeof *out);
	strncpy(out->name, worst ? worst_ch[(number - 1) % 16] : c->name, CODEPLUG_NAME_LEN);
	out->rx_hz = out->tx_hz = c->hz;
	if (number <= 2 || number == 10 || number == 13 || number == 16)
		out->tx_hz = c->hz + (c->hz > 147000000 ? 600000 : -600000);	// repeaters
	out->mode = c->mode;
	out->bw = RADIO_BW_25K;
	out->power = CODEPLUG_POWER_DEFAULT;
	if (c->mode == RADIO_MODE_FM && number <= 16) {
		out->tx_tone.type = TONE_CTCSS;
		out->tx_tone.value = 1000;
	}
	out->color_code = 1;
	if (worst) {
		// The widest a frequency and a color code print: 453.6375, CC15. A 12.5 kHz channel with four
		// decimals and a two-digit color code ran off dual watch's third row on the DM-32UV class (#837)
		out->rx_hz += 12500;
		out->tx_hz += 12500;
		out->color_code = 15;
	}
	out->timeslot = 1;
	out->contact = 1;	// TG 3100 USA
	out->listen_list = 1;
	out->rx_only = number == 25 || number == 26;	// NOAA
	return true;
}

// Channel tags (codeplug_tag.c): no tag area here; a copy keeps its kind in sim_edits already
bool codeplug_tag_copy(uint16_t from, uint16_t to, const channel_t *ch)
{
	(void)from;
	(void)to;
	(void)ch;
	return true;
}

static bool sim_tscc;		// below: the "tscc" token
#if CONFIG_P25
static bool p25_radio;		// below: the "p25" token
// A stored P25 channel's block (p25_codeplug.c): the defaults (NAC 293, normal squelch)
bool p25_conv_params(uint16_t number, const channel_t *ch, p25_conv_t *out)
{
	if (ch->kind != CODEPLUG_KIND_P25)
		return false;
	out->rx_nac = out->tx_nac = P25_NAC_DEFAULT;
	out->squelch = P25_SQUELCH_NORMAL;
	if (sim_air(number) != NULL)
		*out = sim_air(number)->p25;	// as the editor saved it
	return true;
}
bool radio_p25_fits(void) { return p25_radio; }
#endif
#if CONFIG_NXDN
static bool nxdn_radio;		// below: the "nxdn" token
bool radio_nxdn_fits(void) { return nxdn_radio; }
// A stored NXDN channel's set-up (nxdn_codeplug.c): 9600 bit/s, RAN 1, unless the editor saved a block
bool nxdn_conv_load(uint16_t number, const channel_t *ch, nxdn_conv_cfg_t *out)
{
	if (ch->kind != CODEPLUG_KIND_NXDN)
		return false;
	memset(out, 0, sizeof *out);
	out->conv = (nxdn_conv_t){ .rate9600 = true, .rx_ran = 1, .tx_ran = 1, .squelch = NXDN_SQUELCH_RAN };
	if (sim_air(number) != NULL)
		out->conv = sim_air(number)->nxdn;
	out->unit_id = 1;
	out->target = 1;
	return true;
}
#endif

#if CONFIG_YSF
static bool ysf_radio;		// below: the "ysf" token
bool radio_ysf_fits(void) { return ysf_radio; }
// A stored YSF channel's DG-IDs (ysf_codeplug.c): 0 and 0, unless the editor saved a block
bool ysf_chan_load(uint16_t number, const channel_t *ch, ysf_chan_t *out)
{
	if (ch->kind != CODEPLUG_KIND_YSF)
		return false;
	memset(out, 0, sizeof *out);
	if (sim_air(number) != NULL)
		*out = sim_air(number)->ysf;
	return true;
}
// Who this radio is on air: a fixed radio ID, as a chip's would be, and the callsign from the radio name
void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak)
{
	strcpy(out, "K7Q2Z");
	if (weak)
		*weak = false;
}
// The codeplug's YSF callsign: "N0CALL" in the simulated codeplug, none after the noysfcall token
static bool sim_no_ysf_call;
void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1])
{
	// The typed one (My radio), else the codeplug's. Never the radio name's (ysf.md 5.2)
	strcpy(out, sim_names[UI_NAME_YSF_CALL][0] ? sim_names[UI_NAME_YSF_CALL] : sim_no_ysf_call ? "" : "N0CALL");
}
static radio_view_t view;	// (defined again below: one object)
// The DG-IDs set (quick settings): the view shows them at once; dgid (transmit), rxdgid and dgchan
// in the results
static int sim_dgid = -1, sim_rxdgid = -1, sim_dgchan = -1;
static ysf_chan_t sim_ysf_vfo;	// the VFO's own
bool ui_svc_ysf_set(uint8_t tx, uint8_t rx, bool vw, uint16_t chan)
{
	if (tx > RADIO_YSF_DGID_MAX || rx > RADIO_YSF_DGID_MAX)
		return false;
	sim_dgid = tx;
	sim_rxdgid = rx;
	sim_dgchan = chan;
	view.ysf.tx_dgid = tx;
	view.ysf.rx_dgid = rx;
	view.ysf.tx_vw = vw;
	if (chan == 0)
		sim_ysf_vfo = (ysf_chan_t){ .rx_dgid = rx, .tx_dgid = tx, .tx_vw = vw };
	return true;
}
// Rooms: a command is recorded (wxcmd, wxarg in the results); the node's replies come from the wxdx and wxrooms
// tokens
static radio_ysf_wx_t sim_wx = { .asked_cmd = YSF_WX_NONE };
static ysf_wx_room_t sim_wx_rooms[YSF_WX_ROOMS];
static int sim_wx_cmd = -1;
static uint32_t sim_wx_arg;
static uint16_t sim_wx_first = 1;	// the list asked for: the page's first once the answer is here, as radio_ysf.c
bool ui_svc_ysf_wx(uint8_t cmd, uint32_t arg, const char *text)
{
	(void)text;
	if (view.ch.mode != RADIO_MODE_YSF)
		return false;
	sim_wx_cmd = cmd;
	sim_wx_arg = arg;
	sim_wx.asked++;
	sim_wx.asked_cmd = cmd;
	if (cmd == YSF_WX_ALL || cmd == YSF_WX_SEARCH)
		sim_wx_first = (uint16_t)(arg ? arg : 1);
	return true;
}
void ui_svc_ysf_wx_state(radio_ysf_wx_t *out) { *out = sim_wx; }
bool ui_svc_ysf_wx_room(uint8_t i, ysf_wx_room_t *out)
{
	if (i >= sim_wx.rooms)
		return false;
	*out = sim_wx_rooms[i];
	return true;
}
#endif

// Zones the zone editor wrote (ui_svc_zone_edit, the real zone_edit.c on these fakes): once one is written, every
// zone is a copy here, which the editor changes
#define SIM_ZONES	6
static zone_t sim_z[SIM_ZONES];
static uint16_t sim_zn;
static bool sim_zones_edited;
static uint16_t sim_zone_written;
static bool sim_zone_builtin(uint16_t index, zone_t *out);

uint16_t codeplug_zone_count(void) { return sim_zones_edited ? sim_zn : 3; }

// A codeplug written while the radio runs (cpwrite, cpdel:N, zonesize:Z,N): codeplug_serial() moves on
static uint32_t sim_cp_serial, sim_serial_epoch;
static bool sim_cp_insert;		// cpwrite: zone 0 starts with channel 40, its other channels one position down
static uint16_t sim_cp_deleted;		// cpdel:N: channel N is in no zone
static uint8_t sim_zone_size[3];	// zonesize:Z,N: zone Z has its first N channels only (0: all)
uint32_t codeplug_serial(void) { return sim_cp_serial; }
#if CONFIG_M17
static char sim_m17_call[10];
static char sim_m17_dst[8][10];
static uint8_t sim_m17_dst_n;
static bool sim_m17_fail;
static bool sim_m17_model, sim_m17_queue_fail;
static uint32_t sim_m17_generation, sim_m17_requests, sim_m17_queued;
static uint64_t sim_m17_override, sim_m17_request_dst, sim_m17_vfo_dst[2];
static uint32_t sim_m17_can_queued;
static uint8_t sim_m17_can_value, sim_m17_vfo_can;
static bool sim_m17_can_field_squelch, sim_m17_vfo_squelch;
static uint8_t sim_kv_serial;
uint8_t codeplug_kv_serial(void) { return (uint8_t)(sim_kv_serial + (uint8_t)sim_cp_serial); }
#endif

bool codeplug_zone(uint16_t index, zone_t *out)
{
	if (sim_zones_edited) {
		if (index >= sim_zn)
			return false;
		*out = sim_z[index];
		return true;
	}
	return sim_zone_builtin(index, out);
}

static bool sim_zone_builtin(uint16_t index, zone_t *out)
{
	if (index >= 3)
		return false;
	memset(out, 0, sizeof *out);
	if (worst) {
		strncpy(out->name, worst_zone[index], CODEPLUG_NAME_LEN);
		out->count = CODEPLUG_ZONE_MAX;
		for (uint16_t i = 0; i < out->count; i++)
			out->channels[i] = (uint16_t)(WORST_FIRST + (index * 13u + i) % 40u);
		return true;
	}
	strncpy(out->name, zones[index].name, CODEPLUG_NAME_LEN);
	uint16_t n = sim_zone_size[index] ? sim_zone_size[index] : zones[index].count;
	out->count = 0;
	if (index == 0 && sim_cp_insert)
		out->channels[out->count++] = 40;
	for (uint16_t i = 0; i < n; i++)
		if (zones[index].first + i != sim_cp_deleted)
			out->channels[out->count++] = (uint16_t)(zones[index].first + i);
	return true;
}

static void sim_zones_take(void)
{
	if (sim_zones_edited)
		return;
	for (sim_zn = 0; sim_zn < 3; sim_zn++)
		sim_zone_builtin(sim_zn, &sim_z[sim_zn]);
	sim_zones_edited = true;
}

bool codeplug_zones_stored(void) { return true; }
uint16_t codeplug_zone_capacity(void) { return CODEPLUG_ZONE_MAX; }
uint16_t codeplug_zone_written(void) { return sim_zone_written; }
uint16_t codeplug_zone_add_index(void) { return codeplug_zone_count(); }
// The sim keeps no settings record: nothing to note for a power cut (zone_settle.c, zoneEditTest covers it)
void zone_settle_begin(bool deleted, uint16_t index) { (void)deleted; (void)index; }
void zone_edit_settle(void) {}

// A new zone (index = the count) goes last: the sim has no slots to reuse
bool codeplug_set_zone(uint16_t index, const zone_t *z)
{
	sim_zones_take();
	if (index > sim_zn || (index == sim_zn && sim_zn >= SIM_ZONES))
		return false;
	sim_z[index] = *z;
	if (index == sim_zn)
		sim_zn++;
	sim_zone_written = index;
	sim_cp_serial++;
	sim_rec.codeplug_writes++;
	return true;
}

bool codeplug_delete_zone(uint16_t index)
{
	sim_zones_take();
	if (index >= sim_zn)
		return false;
	memmove(&sim_z[index], &sim_z[index + 1u], (size_t)(sim_zn - index - 1u) * sizeof sim_z[0]);
	sim_zn--;
	sim_cp_serial++;
	sim_rec.codeplug_writes++;
	return true;
}

bool codeplug_set_channel(uint16_t number, const channel_t *ch) { return ui_svc_write_channel(number, ch, 0); }
// Only a channel the editor wrote (Copy here's rollback when its zone write fails)
bool codeplug_delete_channel(uint16_t number)
{
	for (uint8_t i = 0; i < n_edits; i++) {
		if (sim_edits[i].number == number) {
			sim_edits[i] = sim_edits[--n_edits];
			return true;
		}
	}
	return false;
}
void storage_lock(void) { }
void storage_unlock(void) { }

static radio_view_t view;
static void load_channel(void);
static ui_dual_ref_t sim_dual[2];

// The zone editor's job, run at once. The radio follows its zone through zone_edit's log as the radio core's reload
// does, and stays on its channel (by number); a refusal is the job's failure toast
bool ui_svc_zone_edit(const zone_op_t *op)
{
	uint32_t from = zone_edit_shifts();
	zone_edit_result_t r = zone_edit_apply(op, NULL);
	if (r != ZONE_EDIT_OK) {
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = UI_EV_SAVE_FAILED;
		snprintf(ev.text, sizeof ev.text, "Zone edit refused (%d)", (int)r);
		ui_notify(&ev);
		return true;
	}
	uint16_t to;
	for (int i = 0; i < 2; i++) {
		// Dual watch's channels follow their zones as in the radio core; the UI finds a deleted one's channel again
		if (!sim_dual[i].vfo && zone_edit_map(from, zone_edit_shifts(), sim_dual[i].zone, &to) != ZONE_MAP_LOST)
			sim_dual[i].zone = to;
	}
	if (view.vfo)
		return true;
	zone_t z;
	if (zone_edit_map(from, zone_edit_shifts(), view.zone_index, &to) == ZONE_MAP_GONE)
		view.zone_pos = 0;
	view.zone_index = to < codeplug_zone_count() ? to : (uint16_t)(codeplug_zone_count() - 1u);
	if (codeplug_zone(view.zone_index, &z) && zone_list_find(&z, view.channel_number) >= 0)
		view.zone_pos = (uint16_t)zone_list_find(&z, view.channel_number);
	uint16_t pos = view.zone_pos;
	load_channel();
	view.zone_pos = pos;
	return true;
}

uint32_t codeplug_dmr_id(void) { return 9996543; }

// Contacts the contact editor saved (ui_svc_write_contact): at the numbers past the built-in ones
#define SIM_CONTACT_EDITS	4
static struct { uint16_t index; contact_t c; } sim_ct_edits[SIM_CONTACT_EDITS];
static uint8_t n_ct_edits;

#if CONFIG_CONTACT_EDIT
bool ui_svc_write_contact(uint16_t index, const contact_t *c)
{
	if (n_ct_edits == SIM_CONTACT_EDITS)
		return false;
	sim_ct_edits[n_ct_edits].index = index;
	sim_ct_edits[n_ct_edits].c = *c;
	n_ct_edits++;
	sim_cp_serial++;
	sim_rec.codeplug_writes++;
	return true;
}
#endif

#define SIM_M17_CT1	200u
#define SIM_M17_CT_LOW	(N_CONTACTS + 1u)	// the first slots no numeric contact holds
// Any contact at a slot, kind contacts too (the codeplug's own readers split them: codeplug_contact, codeplug_kind_contact)
static bool sim_any_contact(uint16_t index, contact_t *out)
{
	for (uint8_t i = 0; i < n_ct_edits; i++) {
		if (sim_ct_edits[i].index == index) {
			*out = sim_ct_edits[i].c;
			return true;
		}
	}
#if CONFIG_M17
	if (sim_m17_ct && (index == sim_m17_ct1 || index == sim_m17_ct1 + 1u)) {
		memset(out, 0, sizeof *out);
		strcpy(out->name, index == sim_m17_ct1 ? "Paddy" : "GB7 hotspot");
		out->type = CONTACT_OF_KIND | 6u;
		// The sim's M17 addresses are slots of its own callsign table (m17_dst_parse): a contact is the slot's number
		uint64_t addr = 0;
		m17_dst_parse(index == sim_m17_ct1 ? "MM9PDY" : "M17-M17 A", &addr);
		out->id = (uint32_t)(addr >> 16);
		out->id_lo = (uint16_t)addr;
		return true;
	}
#endif
	if (full_contacts != 0) {
		// "TG 100001" ... a talkgroup at each number, none at 3, 6, 9 ...; past the built-in ones
		if (index <= N_CONTACTS || index > full_contacts || (index % 3u == 0 && !full_solid))
			goto builtin;
		memset(out, 0, sizeof *out);
		out->id = 100000u + index;
		snprintf(out->name, sizeof out->name, "Long %u", (unsigned)index);
		out->type = CONTACT_GROUP;
		return true;
	}
builtin:
	if (worst) {
		if (index < 1 || index > N_WORST)
			return false;
		memset(out, 0, sizeof *out);
		strncpy(out->name, worst_contacts[index - 1].name, CODEPLUG_NAME_LEN);
		out->id = worst_contacts[index - 1].id;
		out->type = worst_contacts[index - 1].type;
		return true;
	}
	if (index < 1 || index > N_CONTACTS)
		return false;
	memset(out, 0, sizeof *out);
	strncpy(out->name, contacts[index - 1].name, CODEPLUG_NAME_LEN);
	out->id = contacts[index - 1].id;
	out->type = contacts[index - 1].type;
	return true;
}

bool codeplug_contact(uint16_t index, contact_t *out)
{
	return sim_any_contact(index, out) && !(out->type & CONTACT_OF_KIND);
}

bool codeplug_kind_contact(uint16_t index, uint8_t kind, contact_t *out)
{
	return sim_any_contact(index, out) && out->type == (CONTACT_OF_KIND | kind);
}

bool codeplug_contacts_each(codeplug_contact_fn fn, void *ctx)
{
	contact_t c;
	for (uint16_t i = 1; i <= CODEPLUG_CONTACTS_MAX; i++) {
		if (!fn(i, sim_any_contact(i, &c) ? &c : NULL, ctx))
			break;
	}
	return true;
}

uint16_t codeplug_contact_find_index(uint32_t id, bool group, contact_t *out)
{
	for (uint16_t i = 1; id != 0 && i <= CODEPLUG_CONTACTS_MAX; i++) {
		if (codeplug_contact(i, out) && out->id == id && (out->type != CONTACT_PRIVATE) == group)
			return i;
	}
	return 0;
}

bool codeplug_contact_find(uint32_t id, bool group, contact_t *out)
{
	return codeplug_contact_find_index(id, group, out) != 0;
}

bool codeplug_channel_name(uint16_t number, char out[CODEPLUG_NAME_LEN + 1])
{
	channel_t ch;
	if (!codeplug_channel(number, &ch))
		return false;
	memcpy(out, ch.name, CODEPLUG_NAME_LEN + 1);
	return true;
}

bool codeplug_channel_used(uint16_t number)
{
	channel_t ch;
	return codeplug_channel(number, &ch);
}

bool codeplug_channel_names_each(codeplug_name_fn fn, void *ctx, bool names)
{
	char name[CODEPLUG_NAME_LEN + 1];
	uint16_t top = codeplug_channel_count();
	for (uint16_t n = 1; n <= top; n++) {
		bool used = codeplug_channel_name(n, name);
		if (!fn(n, !used ? NULL : names ? name : "", ctx))
			break;
	}
	return true;
}

bool codeplug_zone_name(uint16_t index, char out[CODEPLUG_NAME_LEN + 1])
{
	zone_t z;
	if (!codeplug_zone(index, &z))
		return false;
	memcpy(out, z.name, CODEPLUG_NAME_LEN + 1);
	return true;
}

bool codeplug_listen_list(uint16_t index, listen_list_t *out)
{
	static const uint16_t l1[] = { 1, 2, 3, 4, 5 };	// USA, World, N.Amer, Mass, TAC 310
	if (index != 1)
		return false;
	memset(out, 0, sizeof *out);
	strcpy(out->name, "County");
	out->count = sizeof l1 / sizeof l1[0];
	memcpy(out->contacts, l1, sizeof l1);
	return true;
}

static const char *contact_name(uint32_t id, bool group)
{
	if (worst) {
		for (size_t i = 0; i < N_WORST; i++)
			if (worst_contacts[i].id == id && (worst_contacts[i].type == CONTACT_GROUP) == group)
				return worst_contacts[i].name;
		return "";
	}
	for (size_t i = 0; i < N_CONTACTS; i++)
		if (contacts[i].id == id && (contacts[i].type == CONTACT_GROUP) == group)
			return contacts[i].name;
	return "";
}

// ---------------- the radio core ----------------

static radio_view_t view;
static uint32_t serial;
#if CONFIG_SATELLITE_TLE
static radio_satellite_view_t satellite_view;
#endif
static channel_t ch_saved;	// the channel as stored (temporary changes are on view.ch)
static uint32_t temp_target;	// temporary talk target (0 = channel default)
static bool temp_private;
#if CONFIG_BENCH_DIAG && CONFIG_P25
static uint8_t p25_pattern;
void ui_svc_p25_pattern(uint8_t id) { p25_pattern = id; }
#endif
static uint32_t focus_id;
static bool focus_private;
// The VFO's own mode, color code, slot and talk target: kept while on a channel (core/radio/radio_sm.c vfo_ch)
static uint8_t vfo_mode = RADIO_MODE_FM, vfo_cc = 1, vfo_ts = 1, vfo_bw = RADIO_BW_25K;
static uint32_t vfo_rx_hz = 146520000, vfo_tx_hz = 146520000;
static subtone_t vfo_rx_tone, vfo_tx_tone;
static uint32_t vfo_talk;
static bool vfo_talk_private;
// The other VFO (dual watch gives each channel its own), swapped with the ones above by sim_vfo_use
typedef struct {
	uint8_t mode, cc, ts, bw;
	uint32_t rx_hz, tx_hz, talk;
	subtone_t rx_tone, tx_tone;
	bool talk_private;
} sim_vfo_t;
static sim_vfo_t vfo_other;
static void sim_vfo_get(sim_vfo_t *o)
{
	*o = (sim_vfo_t){ vfo_mode, vfo_cc, vfo_ts, vfo_bw, vfo_rx_hz, vfo_tx_hz, vfo_talk, vfo_rx_tone, vfo_tx_tone,
			  vfo_talk_private };
}
static void sim_vfo_use(uint8_t idx)
{
	if (idx == view.vfo_index)
		return;
	if (view.vfo) {		// the changes made in it (bandwidth, tones) are its own
		vfo_rx_hz = view.ch.rx_hz;
		vfo_tx_hz = view.ch.tx_hz;
		vfo_rx_tone = view.ch.rx_tone;
		vfo_tx_tone = view.ch.tx_tone;
		vfo_bw = view.ch.bw;
		vfo_mode = view.ch.mode;
		vfo_cc = view.ch.color_code;
		vfo_ts = view.ch.timeslot;
	}
	sim_vfo_t t = vfo_other;
	sim_vfo_get(&vfo_other);
	vfo_mode = t.mode;
	vfo_cc = t.cc;
	vfo_ts = t.ts;
	vfo_bw = t.bw;
	vfo_rx_hz = t.rx_hz;
	vfo_tx_hz = t.tx_hz;
	vfo_talk = t.talk;
	vfo_rx_tone = t.rx_tone;
	vfo_tx_tone = t.tx_tone;
	vfo_talk_private = t.talk_private;
	view.vfo_index = idx;
}
static uint8_t sim_sel;
static uint32_t reply_until;
static uint32_t ptt_up_at;
static bool rx_on;
static uint32_t check_due, check_id;

const radio_view_t *sim_view(void) { return &view; }
void radio_get_view(radio_view_t *v) { *v = view; }
uint32_t radio_view_serial(void) { return serial; }
static int32_t sim_step;	// UI_SET_VFO_STEP: 0 auto (the width's), else 10 Hz units
static void changed(void)
{
	view.vfo_step_hz = sim_step == 833 ? 8333u : sim_step > 0 ? (uint32_t)sim_step * 10u :
			   view.ch.bw == RADIO_BW_25K ? 25000u : 12500u;
	view.vfo_step_auto = sim_step == 0;
	serial++;
}

static void default_target(void)
{
	contact_t c;
	view.dmr.target_manual = temp_target != 0;
	if (view.vfo && !temp_target) {
		view.dmr.target_id = vfo_talk != 0 ? vfo_talk : 9;
		view.dmr.target_private = vfo_talk != 0 && vfo_talk_private;
		strcpy(view.dmr.target_name, contact_name(view.dmr.target_id, !view.dmr.target_private));
	} else if (temp_target) {
		view.dmr.target_id = temp_target;
		view.dmr.target_private = temp_private;
		strcpy(view.dmr.target_name, contact_name(temp_target, !temp_private));
	} else if (codeplug_contact(view.ch.contact, &c)) {
		view.dmr.target_id = c.id;
		view.dmr.target_private = c.type == CONTACT_PRIVATE;
		strcpy(view.dmr.target_name, c.name);
	}
}

#if CONFIG_DMR_TRUNK
// Trunked channels (dmr-trunking-codeplug.md 4), after the "t3" token: channel 3 uses the system "County", set up; channel 5
// "Metro", not set up. On a usable one the radio is registered; "t3state:" changes what it is doing
static bool t3_tagged;
int ui_svc_t3_channel(uint16_t num, const channel_t *ch, bool *usable)
{
	(void)ch;
	if (worst && num > 984)
		num -= 984;	// the worst-case codeplug numbers the same positions from 985
	if (!t3_tagged || (num != 3 && num != 5))
		return -1;
	if (usable != NULL)
		*usable = num == 3;
	return num == 3 ? 0 : 1;
}
bool ui_svc_t3_name(uint8_t n, char *name)
{
	static const char *const names[] = { "County", "Metro" };
	if (n > 1)
		return false;
	strcpy(name, names[n]);
	return true;
}
void ui_svc_t3_reject(void)
{
	view.t3.ring_src = 0;
	serial++;
}

void ui_svc_t3_end(void)
{
	view.t3.in_phone = false;
	view.t3.state = T3_CAMPED;
	serial++;
}

void ui_svc_t3_poll(uint32_t id)
{
	(void)id;
	view.t3.polls++;
}
// The digits staged for a gateway call ("dial" check), and the caller's number "t3cli:" gives the gateway 0xFFFEC0
static char t3_dial_digits[17], t3_cli_digits[45];	// RREQ_T3_DIAL stages up to 16; a CLI is up to T3_DIAL_MAX
void ui_svc_t3_dial(const char *digits)
{
	snprintf(t3_dial_digits, sizeof t3_dial_digits, "%s", digits);
}
bool ui_svc_t3_cli(uint32_t gw, bool ring, char *out, size_t len)
{
	if (gw != 0xFFFEC0u || len == 0 || !view.t3.on)
		return false;
	snprintf(out, len, "%s", view.t3.state == T3_FOLLOW || (ring && view.t3.ring_src == gw) ? t3_cli_digits : "");
	return true;
}
static void t3_view(void)
{
	bool usable = false;
	int sys = view.vfo ? -1 : ui_svc_t3_channel(view.channel_number, NULL, &usable);
	uint32_t backs = view.t3.backs;
	uint16_t poll_fails = view.t3.poll_fails;
	memset(&view.t3, 0, sizeof view.t3);
	view.t3.backs = backs;
	view.t3.poll_fails = poll_fails;
	if (sys < 0)
		return;
	view.t3.sys = (uint8_t)(sys + 1);
	view.t3.unavail = !usable;
	view.t3.on = usable;
	view.t3.state = usable ? T3_CAMPED : T3_OFF;
	view.t3.reg = usable ? T3_REG_OK : T3_REG_UNKNOWN;
}
#endif

// The mode settings in force, as the radio core's view has them: the stored channel's tag, or the VFO's own
static void view_codes(void)
{
#if CONFIG_P25
	p25_conv_t p25;
	view.p25.rx_nac = !view.vfo && p25_conv_params(view.channel_number, &view.ch, &p25) ? p25.rx_nac : P25_NAC_DEFAULT;
	view.p25.flags &= (uint8_t)~RADIO_P25_ON;
	if (view.ch.mode == RADIO_MODE_P25)
		view.p25.flags |= RADIO_P25_ON;
#endif
#if CONFIG_NXDN
	nxdn_conv_cfg_t nxdn = { .conv = { .rate9600 = true, .tx_ran = 1 } };
	view.nxdn.flags &= (uint8_t)~(RADIO_NXDN_ON | RADIO_NXDN_9600);
	if (!view.vfo)
		nxdn_conv_load(view.channel_number, &view.ch, &nxdn);
	if (view.ch.mode == RADIO_MODE_NXDN)
		view.nxdn.flags |= RADIO_NXDN_ON;
	view.nxdn.tx_ran = nxdn.conv.tx_ran;
	view.nxdn.rx_ran = nxdn.conv.rx_ran;
	if (nxdn.conv.rate9600)
		view.nxdn.flags |= RADIO_NXDN_9600;
#endif
#if CONFIG_YSF
	ysf_chan_t ysf = sim_ysf_vfo;
	view.ysf.flags &= (uint8_t)~RADIO_YSF_ON;
	if (!view.vfo)
		ysf_chan_load(view.channel_number, &view.ch, &ysf);
	if (view.ch.mode == RADIO_MODE_YSF)
		view.ysf.flags |= RADIO_YSF_ON;
	view.ysf.rx_dgid = ysf.rx_dgid;
	view.ysf.tx_dgid = ysf.tx_dgid;
	view.ysf.tx_vw = ysf.tx_vw;
#endif
}

static void load_channel(void)
{
	zone_t z;
	codeplug_zone(view.zone_index, &z);
	view.zone_size = z.count;
	if (view.zone_pos >= z.count)
		view.zone_pos = 0;
	strcpy(view.zone_name, z.name);
	view.channel_number = z.channels[view.zone_pos];
	codeplug_channel(view.channel_number, &ch_saved);
	view.ch = ch_saved;
#if CONFIG_M17
	if (sim_m17_model && view.ch.kind == CODEPLUG_KIND_M17)
		view.ch.mode = RADIO_MODE_M17;
#endif
	view.power = board.power_default;
	view.temp = 0;
	view.temporary = false;
	view.split = RADIO_SPLIT_OFF;
	view.split_ok = !ch_saved.rx_only && ch_saved.tx_hz != 0 && ch_saved.tx_hz != ch_saved.rx_hz;
	view.squelch = ch_saved.squelch != 0 ? ch_saved.squelch : 5;
	temp_target = 0;
	view.dmr.hear_all_latch = false;	// the latch ends with the channel, as in the radio core
	view.dmr.hear_all = view.monitor;
#if CONFIG_DMR_TRUNK
	t3_view();
#endif
#if CONFIG_P25
	if (view.ch.kind == CODEPLUG_KIND_P25 && radio_p25_fits())
		view.ch.mode = RADIO_MODE_P25;	// a tag's mode, as the radio core's view has it
#endif
#if CONFIG_NXDN
	if (view.ch.kind == CODEPLUG_KIND_NXDN && radio_nxdn_fits())
		view.ch.mode = RADIO_MODE_NXDN;
#endif
#if CONFIG_YSF
	if (view.ch.kind == CODEPLUG_KIND_YSF && radio_ysf_fits())
		view.ch.mode = RADIO_MODE_YSF;
#endif
	view_codes();
	view.dmr.active = view.ch.mode == RADIO_MODE_DMR;
	view.dmr.codec = true;
	view.dmr.cc = view.dmr.rx_cc = view.ch.color_code;
	view.dmr.ts = view.ch.timeslot;
	view.dmr.reply_active = false;
	reply_until = 0;
	default_target();
	changed();
}

void sim_lock_on_back(bool on)
{
	board.lock_on_back = on;
}

void sim_no_key_lock(bool on)
{
	board.no_key_lock = on;
}

void sim_star_space(bool on)
{
	board.text_star_space = on;
}

void sim_worst(bool on)
{
	worst = on;
	if (on) {
		view.zone_pos = 2;
		load_channel();
	}
}

static void set_temp(uint8_t bit)
{
	view.temp |= bit;
	view.temporary = true;
	changed();
}

static void retune(void);
static void to_selected(void);
void radio_req_channel_step(int8_t dir)
{
	retune();
	view.vfo = false;
	view.zone_pos = (uint16_t)((view.zone_pos + view.zone_size + dir) % view.zone_size);
	load_channel();
}
void radio_req_zone_pos(uint16_t pos) { retune(); view.vfo = false; view.zone_pos = pos; load_channel(); }
void radio_req_zone(uint16_t index) { retune(); view.zone_index = index; view.zone_pos = 0; load_channel(); }
static void sim_vfo(bool on);
void radio_req_vfo(bool on)
{
	retune();
	sim_vfo(on);
#if CONFIG_DMR_TRUNK
	t3_view();
#endif
}
static void sim_vfo(bool on)
{
	view.vfo = on;
	if (on) {
		memset(&view.ch, 0, sizeof view.ch);
		strcpy(view.ch.name, "VFO");
		view.ch.rx_hz = vfo_rx_hz;
		view.ch.tx_hz = vfo_tx_hz;
		view.ch.rx_tone = vfo_rx_tone;
		view.ch.tx_tone = vfo_tx_tone;
		view.ch.bw = vfo_bw;
		view.ch.power = CODEPLUG_POWER_DEFAULT;
		view.ch.mode = vfo_mode;
		view.ch.color_code = vfo_cc;
		view.ch.timeslot = vfo_ts;
		view.dmr.active = vfo_mode == RADIO_MODE_DMR;
		view.dmr.cc = view.dmr.rx_cc = vfo_cc;
		view.dmr.ts = vfo_ts;
		view.channel_number = 0;
		view.temp = 0;		// the VFO has no temporary changes
		view.temporary = false;
		view.split = RADIO_SPLIT_OFF;
		view.split_ok = false;
		temp_target = 0;
		view_codes();
		default_target();
		changed();
	} else {
		load_channel();
	}
}
// board_tx_band on this file's writable board (board.h's inline one reads the const declaration)
static int sim_tx_band(uint32_t hz)
{
	for (uint8_t i = 0; i < board.band_count; i++)
		if (hz >= board.bands[i].lo_hz && hz <= board.bands[i].hi_hz && board.bands[i].tx)
			return i;
	return -1;
}
// As the radio core (vfo_set_hz): a split keeps its offset within one transmit band, else it is simplex
static void sim_vfo_rx(uint32_t hz)
{
	uint32_t tx = vfo_tx_hz - vfo_rx_hz + hz;
	int band = sim_tx_band(hz);
	bool carries = band >= 0 && sim_tx_band(vfo_rx_hz) == band && sim_tx_band(tx) == band;
	vfo_rx_hz = hz;
	vfo_tx_hz = carries ? tx : hz;
}
void radio_req_vfo_step(int8_t dir)
{
	retune();
	sim_vfo_rx(view.ch.rx_hz + dir * view.vfo_step_hz);
	view.ch.rx_hz = vfo_rx_hz;
	view.ch.tx_hz = vfo_tx_hz;
	changed();
}
// As the radio core: off the VFO, the VFO opens on the frequency (Find's Tune VFO)
void radio_req_vfo_set(uint32_t hz)
{
	retune();
	sim_vfo_rx(hz);
	if (!view.vfo)
		sim_vfo(true);
	view.ch.rx_hz = vfo_rx_hz;
	view.ch.tx_hz = vfo_tx_hz;
	changed();
}
void radio_req_vfo_tx(uint32_t hz)
{
	if (!view.vfo || sim_tx_band(hz ? hz : vfo_rx_hz) < 0)
		return;
	vfo_tx_hz = view.ch.tx_hz = hz ? hz : vfo_rx_hz;
	changed();
}
// Copy to VFO as the radio core does (core/radio/radio_sm.c vfo_copy): what is in effect now is the VFO's own
uint8_t ui_svc_vfo_copy(const radio_view_t *v)
{
	if (v->vfo)
		return VFO_COPY_ALREADY;
	if (v->ch.mode == RADIO_MODE_DMR ? !(CONFIG_VFO && CONFIG_DMR) : !(CONFIG_VFO && CONFIG_FM))
		return VFO_COPY_NO_MODE;
	if (v->ch.rx_hz < 136000000 || v->ch.rx_hz > 480000000 || (v->ch.rx_hz > 174000000 && v->ch.rx_hz < 400000000))
		return VFO_COPY_OUT_OF_BAND;
	if (view.scan == 3) {	// dual watch: a VFO the other channel isn't on
		const ui_dual_ref_t *o = &sim_dual[!sim_sel];
		uint8_t idx = view.vfo_index;
		sim_vfo_use(o->vfo && o->pos == idx ? (uint8_t)!idx : idx);
	}
	retune();
	vfo_rx_hz = v->ch.rx_hz;
	vfo_tx_hz = v->ch.tx_hz ? v->ch.tx_hz : v->ch.rx_hz;
	vfo_bw = v->ch.bw;
	vfo_mode = v->ch.mode;
	if (v->ch.mode == RADIO_MODE_DMR) {
		vfo_cc = v->ch.color_code;
		vfo_ts = v->ch.timeslot;
		vfo_talk = v->dmr.target_id;
		vfo_talk_private = v->dmr.target_private;
	} else {
		vfo_rx_tone = v->ch.rx_tone;
		vfo_tx_tone = v->ch.tx_tone;
	}
	sim_vfo(true);
	return VFO_COPY_OK;
}
void radio_req_monitor(bool down)
{
	if (down)
		to_selected();
	// As the radio core (#19): on DMR a short press toggles digital monitor on its release; FM holds it open
	if (view.ch.mode == RADIO_MODE_DMR && !view.monitor) {
		if (!down) {
			view.dmr.hear_all_latch = !view.dmr.hear_all_latch;
			view.dmr.hear_all = view.dmr.hear_all_latch;
		}
	} else {
		view.monitor = down;
	}
	changed();
}
void radio_req_power(int8_t dir)
{
	to_selected();
	view.power = (uint8_t)((view.power + board.power_count + dir) % board.power_count);
	if (!view.vfo)
		set_temp(RADIO_TEMP_POWER);
	changed();
}
void radio_req_squelch(int8_t dir)
{
	to_selected();
	int s = view.squelch + dir;
	view.squelch = (uint8_t)(s < 0 ? 0 : s > 9 ? 9 : s);
	if (!view.vfo)
		set_temp(RADIO_TEMP_SQUELCH);
	changed();
}
void radio_req_clear_temporary(void)
{
	to_selected();
	if (view.vfo)
		return;
	view.ch = ch_saved;
	view.power = board.power_default;
	view.squelch = ch_saved.squelch != 0 ? ch_saved.squelch : 5;
	view.temp = 0;
	view.temporary = false;
	view.split = RADIO_SPLIT_OFF;
	view.dmr.active = view.ch.mode == RADIO_MODE_DMR;
	view.dmr.cc = view.dmr.rx_cc = view.ch.color_code;
	view.dmr.ts = view.ch.timeslot;
	temp_target = 0;
	default_target();
	changed();
}
// A setting that retunes ends dual watch on the selected channel, as the radio core does (radio-features.md 2.1): the
// change is made there, and the UI starts the watch again
static void sim_tune(int pane);
static void retune(void)
{
	if (view.scan == 3) {
		sim_tune(sim_sel);
		view.scan = 0;
	}
}
void radio_req_bandwidth(radio_bw_t bw) { retune(); view.ch.bw = bw; if (!view.vfo) set_temp(RADIO_TEMP_BW); changed(); }
void radio_req_tone(uint8_t which, subtone_t tone)
{
	retune();
	if (which & RADIO_TONE_TX) view.ch.tx_tone = tone;
	if (which & RADIO_TONE_RX) view.ch.rx_tone = tone;
	if (!view.vfo)
		set_temp((which & RADIO_TONE_TX ? RADIO_TEMP_TX_TONE : 0) | (which & RADIO_TONE_RX ? RADIO_TEMP_RX_TONE : 0));
	changed();
}
// Talkaround and reverse, frequencies only (the radio core's tones are tested in radioCoreTest)
void radio_req_split(uint8_t split)
{
	to_selected();
	if (view.vfo || !view.split_ok || split >= RADIO_SPLIT_COUNT || view.state == RS_TX || view.hotspot ||
	    (split == RADIO_SPLIT_REVERSE && view.ch.mode == RADIO_MODE_DMR))
		return;
	retune();
	view.split = split;
	view.ch.rx_hz = split == RADIO_SPLIT_REVERSE ? ch_saved.tx_hz : ch_saved.rx_hz;
	view.ch.tx_hz = split == RADIO_SPLIT_OFF ? ch_saved.tx_hz : ch_saved.rx_hz;
	view.temporary = view.temp != 0 || split != RADIO_SPLIT_OFF;
	changed();
}
void radio_req_reply_cancel(void) { view.dmr.reply_active = false; reply_until = 0; default_target(); changed(); }

static void ptt(bool down)
{
	if (down) {
		to_selected();	// the radio core transmits on the selected channel
		if (view.ch.rx_only || view.rx_unlocked || view.rx_off_band) {
			view.state = RS_TX_DENIED;
			view.tx_deny = view.ch.rx_only && !view.rx_off_band ? TXDENY_RX_ONLY : TXDENY_UNLOCKED;
			changed();
			return;
		}
#if CONFIG_M17 && CONFIG_M17_VOICE
		if (view.ch.mode == RADIO_MODE_M17) {
			char call[10];

			if ((view.m17.fit & AIR_FIT_TX) == 0) {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_AIR_NO_TX;
				changed();
				return;
			}
			if (!ui_svc_m17_call_show(call, NULL)) {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_M17_CALL;
				changed();
				return;
			}
			if ((view.m17.flags & RADIO_M17_VOICE_MEM) == 0) {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_M17_NO_MEM;
				changed();
				return;
			}
		}
#endif
#if CONFIG_YSF
		if (view.ch.mode == RADIO_MODE_YSF && (view.ysf.flags & RADIO_YSF_NO_CALL) != 0) {
			view.state = RS_TX_DENIED;	// as the radio core: no YSF callsign set (ysf.md 5.2)
			view.tx_deny = TXDENY_NO_CALLSIGN;
			changed();
			return;
		}
#endif
		if (view.ch.mode == RADIO_MODE_DMR && sim_tscc) {
			view.state = RS_TX_DENIED;	// as the DMR stack: a conventional channel on a trunked site's carrier
			view.tx_deny = TXDENY_TRUNKED_SITE;
			changed();
			return;
		}
		view.state = RS_TX;
		view.tx_elapsed_ms = 0;
		if (view.scan != 3)
			view.scan = 0;	// as the radio core does: PTT ends a scan; dual watch goes on (SCAN_DUAL)
		if (view.dmr.active) {
			if (focus_id) {
				// one-shot: the focused row's target, kept for the reply window
				view.dmr.target_id = focus_id;
				view.dmr.target_private = focus_private;
				strcpy(view.dmr.target_name, contact_name(focus_id, !focus_private));
				view.dmr.reply_active = true;
			}
			view.dmr.state = RDMR_TX;
			sim_rec.tx_id = view.dmr.target_id;
			sim_rec.tx_private = view.dmr.target_private;
		} else {
			sim_rec.tx_id = view.ch.tx_hz;
			sim_rec.tx_private = false;
		}
		sim_rec.tx_count++;
	} else {
		if (view.state == RS_TX && view.dmr.active && view.dmr.reply_active)
			reply_until = now_ms + REPLY_S * 1000u;
		view.state = RS_IDLE;
		view.dmr.state = RDMR_IDLE;
		view.dtmf_digits[0] = 0;
	}
	changed();
}
void radio_req_ptt(bool down) { ptt(down); }

static void rx_start(uint32_t src, uint32_t dst, bool group, const char *alias)
{
	view.state = RS_RX;
	view.rssi_dbm = -71;
	view.dmr.state = RDMR_RX;
	view.dmr.rssi_dbm = -71;
	memset(&view.dmr.call, 0, sizeof view.dmr.call);
	view.dmr.call.src = src;
	view.dmr.call.dst = group ? dst : view.dmr.own_id;
	view.dmr.call.group = group;
	view.dmr.call.to_us = !group;
	strcpy(view.dmr.call.src_name, contact_name(src, false));
	if (group)
		strcpy(view.dmr.call.dst_name, contact_name(dst, true));
	strncpy(view.dmr.alias, alias != NULL ? alias : "", RADIO_ALIAS_MAX);
	rx_on = true;
	if (!group) {
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = UI_EV_PRIVATE_CALL;
		ev.id = src;
		strcpy(ev.name, view.dmr.call.src_name);
		ui_notify(&ev);
	}
	changed();
}

static void rx_end(void)
{
	if (!rx_on)
		return;
	rx_on = false;
	view.dmr.last = view.dmr.call;
	view.dmr.last_ms = now_ms;
	view.state = RS_IDLE;
	view.dmr.state = RDMR_IDLE;
	view.dmr.alias[0] = 0;
	view.last_rx_ms = now_ms;
	// The reply window: PTT answers on their talkgroup (or them, privately)
	view.dmr.reply_active = true;
	view.dmr.target_id = view.dmr.last.group ? view.dmr.last.dst : view.dmr.last.src;
	view.dmr.target_private = !view.dmr.last.group;
	strcpy(view.dmr.target_name, view.dmr.last.group ? view.dmr.last.dst_name : view.dmr.last.src_name);
	reply_until = now_ms + REPLY_S * 1000u;
	changed();
}

// ---------------- services other packages own (ui_svc.h) ----------------

typedef struct { ui_msg_t m; uint32_t at; uint16_t id; } sim_msg_t;
static sim_msg_t inbox[8];
static uint16_t n_inbox, last_msg_id;
#if CONFIG_M17 && CONFIG_M17_PACKET
typedef struct { ui_msg_t m; uint32_t at, id; } sim_m17_msg_t;
static sim_m17_msg_t m17_inbox[4];
static uint8_t n_m17_inbox;
static uint32_t m17_seq, m17_last_id;
static bool m17_messages;
static bool sim_m17_tx_fit, sim_m17_rx_only, sim_m17_nocall, sim_m17_slot;
static bool sim_m17_pending;
static uint8_t sim_m17_result;
#endif

// The volume feature (a radio without a knob: the VOL key, Settings > Sound > Volume) only with the "softvol" token, so
// the other screens look as on the radios with a knob
static bool soft_volume;
static bool no_sms;
// The broadcast receiver (Settings > Talk & listen > FM broadcast step) only with the "bcast" token, the same way
static bool bcast_rx;
// P25 on this radio (UI_FEAT_P25: the VFO's mode tile offers it) only with the "p25" token; NXDN with "nxdn", YSF
// with "ysf", M17 with "m17". The feature word starts as every bit, so a new mode stays off until its token
static bool p25_radio;
static bool nxdn_radio;
static bool ysf_radio;
static bool m17_radio;
#if CONFIG_M17
bool radio_m17_fits(void) { return m17_radio; }

#include "m17/m17.h"
#include "m17/m17_text.h"

// The UI test does not link the codec. Empty and ALL are broadcast; any other legal address is remembered so a
// saved channel shows the same text again. The wire encoding is m17CodeplugTest's.
bool m17_dst_parse(const char *text, uint64_t *dst)
{
	char clean[10];
	size_t n = 0;

	if (text == NULL)
		text = "";
	while (text[n] != '\0' && n < 9) {
		char c = text[n];
		if (c >= 'a' && c <= 'z')
			c = (char)(c - 'a' + 'A');
		if (c != ' ' && !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '/' || c == '.'))
			return false;
		if (c == ' ' && n == 0)
			return false;
		clean[n++] = c;
	}
	if (text[n] != '\0')
		return false;
	clean[n] = '\0';
	if (n == 0 || strcmp(clean, "ALL") == 0) {
		*dst = M17_ADDR_BROADCAST;
		return true;
	}
	for (uint8_t i = 0; i < sim_m17_dst_n; i++) {
		if (strcmp(sim_m17_dst[i], clean) == 0) {
			*dst = (uint64_t)i + 1u;
			return true;
		}
	}
	if (sim_m17_dst_n >= 8)
		return false;
	memcpy(sim_m17_dst[sim_m17_dst_n], clean, n + 1u);
	*dst = (uint64_t)sim_m17_dst_n + 1u;
	sim_m17_dst_n++;
	return true;
}

bool m17_addr_decode(const uint8_t in[M17_ADDR_BYTES], char *out, size_t outsz)
{
	uint64_t v = 0;

	if (out == NULL || outsz < 4)
		return false;
	for (uint8_t i = 0; i < M17_ADDR_BYTES; i++)
		v = (v << 8) | in[i];
	if (v == M17_ADDR_BROADCAST) {
		strcpy(out, "ALL");
		return true;
	}
	if (v == 0 || v > sim_m17_dst_n)
		return false;
	if (strlen(sim_m17_dst[v - 1u]) + 1u > outsz)
		return false;
	strcpy(out, sim_m17_dst[v - 1u]);
	return true;
}

bool m17_chan_load(uint16_t number, const channel_t *ch, m17_chan_t *out)
{
	const ui_air_conv_t *air;

	if (ch->kind != CODEPLUG_KIND_M17)
		return false;
	out->can = 0;
	out->can_squelch = true;
	out->dst = M17_ADDR_BROADCAST;
	air = sim_air(number);
	if (air != NULL)
		*out = air->m17;
	return true;
}
#endif
// Hardware options (Settings > Advanced > Hardware, hal_hwopt.h) only with the "hwopt" token: a revision that starts
// unset and a plain option
static int8_t hwopt_val[2];
static const char *const hwopt_revs[] = { "V1", "V2", "V3" };
static const char *const hwopt_onoff[] = { "Off", "On" };
static int8_t hwopt_get0(void) { return hwopt_val[0]; }
static int8_t hwopt_get1(void) { return hwopt_val[1]; }
static bool hwopt_set0(uint8_t c) { hwopt_val[0] = (int8_t)c; return true; }
static bool hwopt_set1(uint8_t c) { hwopt_val[1] = (int8_t)c; return true; }
static const hal_hwopt_t sim_hwopts[] = {
	{ .name = "Board revision", .count = 3, .choices = hwopt_revs, .get = hwopt_get0, .set = hwopt_set0, .restart = true },
	{ .name = "Option", .count = 2, .choices = hwopt_onoff, .get = hwopt_get1, .set = hwopt_set1 },
};

// A reference trim (Settings > Advanced > Freq trim) only with the "trim" token, the same way
static bool ref_trim;
// A volume knob the MCU reads (Settings > Key lock > Knob when locked) only with a "knob:<percent>" token
static bool knob_radio;
static bool vol_held;		// ui_svc_volume_hold: the radio ignores the volume knob
uint32_t ui_svc_features(void)
{
	return 0xFFFFFFFFu & ~(no_sms ? UI_FEAT_SMS : 0) & ~(soft_volume ? 0 : UI_FEAT_VOLUME) & ~(bcast_rx ? 0 : UI_FEAT_BCAST) &
	       ~(ref_trim ? 0 : UI_FEAT_REF_TRIM) &
	       ~(knob_radio ? 0 : UI_FEAT_VOLUME_KNOB) & ~(p25_radio ? 0 : UI_FEAT_P25) &
	       ~(nxdn_radio ? 0 : UI_FEAT_NXDN) & ~(ysf_radio ? 0 : UI_FEAT_YSF) & ~(m17_radio ? 0 : UI_FEAT_M17) &
#if CONFIG_M17 && CONFIG_M17_PACKET
	       ~(m17_messages ? 0 : UI_FEAT_M17_PACKET);
#else
	       ~UI_FEAT_M17_PACKET;
#endif
}
// My radio's names (ui_svc_name_*): placeholders, as the user's own would be; a save writes at once
static char sim_names[UI_NAME_COUNT][17];
static void sim_names_reset(void)
{
	strcpy(sim_names[UI_NAME_RADIO], "Q0TEST");
	strcpy(sim_names[UI_NAME_BOOT1], "Q0TEST");
	strcpy(sim_names[UI_NAME_BOOT2], "Jamie Thompson");
	sim_names[UI_NAME_YSF_CALL][0] = '\0';
}
void ui_svc_name_get(uint8_t which, char out[17])
{
	strcpy(out, which < UI_NAME_COUNT ? sim_names[which] : "");
}
bool ui_svc_name_set(uint8_t which, const char *text)
{
	if (which >= UI_NAME_COUNT)
		return false;
	strncpy(sim_names[which], text, 16);
	sim_names[which][16] = '\0';
	sim_rec.codeplug_writes++;
	return true;
}
#if CONFIG_M17
static bool sim_m17_char(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '/' || c == '.';
}

bool ui_svc_m17_call_show(char out[10], bool *stored)
{
	const char *name;
	size_t n, i;

	if (stored != NULL)
		*stored = false;
	out[0] = '\0';
#if CONFIG_M17_PACKET
	if (sim_m17_nocall)
		return false;
#endif
	if (sim_m17_call[0] != '\0') {
		strncpy(out, sim_m17_call, 9);
		out[9] = '\0';
		if (stored != NULL)
			*stored = true;
		return true;
	}
	name = sim_names[UI_NAME_RADIO];
	while (*name == ' ')
		name++;
	n = strcspn(name, " -");
	if (n == 0 || n > 9)
		return false;
	for (i = 0; i < n; i++) {
		char c = name[i] >= 'a' && name[i] <= 'z' ? (char)(name[i] - 'a' + 'A') : name[i];
		if (!sim_m17_char(c))
			return false;
		out[i] = c;
	}
	out[n] = '\0';
	return true;
}

bool ui_svc_m17_call_set(const char *text)
{
	char folded[10];
	size_t n = 0;

	if (sim_m17_fail)
		return false;
	if (text == NULL)
		text = "";
	while (text[n] != '\0') {
		char c;
		if (n >= 9)
			return false;
		c = text[n] >= 'a' && text[n] <= 'z' ? (char)(text[n] - 'a' + 'A') : text[n];
		if (!sim_m17_char(c))
			return false;
		folded[n++] = c;
	}
	folded[n] = '\0';
	memcpy(sim_m17_call, folded, n + 1u);
	sim_rec.codeplug_writes++;
	sim_kv_serial++;
	return true;
}
#endif
void ui_svc_boot_text(char line1[17], char line2[17])
{
	strcpy(line1, sim_names[UI_NAME_BOOT1]);
	strcpy(line2, sim_names[UI_NAME_BOOT2]);
}
// Zone sharing (ui_svc.h): one offer of 7 channels, one of them outside the radio's bands, one trunked on a system the
// radio hasn't set up
static struct {
	bool pending, channel;
	uint32_t src, serial;
	unsigned sends, imports;
	bool sent_one;			// the last send: one channel, from this zone and position
	uint16_t sent_zone, sent_pos;
} zs_sim;
static const struct { const char *name; uint32_t hz; bool dmr; bool in_band; bool unavailable; } zs_chans[] = {
	{ "Club rpt", 146760000, false, true, false }, { "Club DMR", 442375000, true, true, false },
	{ "Simplex", 146520000, false, true, false }, { "Club TG 2", 442375000, true, true, false },
	{ "Field day", 446350000, true, true, false }, { "Club 900", 927500000, true, false, false },
	{ "County Fire", 451000000, true, true, true },
};
#define ZS_SIM_CHANNELS	(sizeof zs_chans / sizeof zs_chans[0])
uint8_t ui_svc_zone_send(uint16_t zone, uint16_t pos, bool one, uint32_t dst, bool group, uint8_t *total)
{
	(void)dst; (void)group;
	zs_sim.sends++;
	zs_sim.sent_one = one;
	zs_sim.sent_zone = zone;
	zs_sim.sent_pos = pos;
	if (total != NULL)
		*total = one ? 1 : 16;
	return one ? 1 : 16;
}
bool ui_svc_zone_offer(ui_zone_offer_t *out)
{
	if (!zs_sim.pending)
		return false;
	memset(out, 0, sizeof *out);
	out->channel = zs_sim.channel;
	out->serial = zs_sim.serial;
	out->src = zs_sim.src;
	out->channels = zs_sim.channel ? 1 : (uint8_t)ZS_SIM_CHANNELS;
	out->in_band = zs_sim.channel ? 1 : (uint8_t)(ZS_SIM_CHANNELS - 1);
	out->unavailable = zs_sim.channel ? 0 : 1;
	strcpy(out->name, zs_sim.channel ? "Club rpt" : "Club net");
	strcpy(out->from, contact_name(zs_sim.src, false));
	return true;
}
void ui_svc_zone_offer_open(uint32_t which) { (void)which; }
bool ui_svc_zone_offer_pending(void) { return zs_sim.pending; }
bool ui_svc_zone_offer_channel(uint32_t which, uint16_t i, ui_zone_offer_ch_t *out)
{
	if (!zs_sim.pending || which != zs_sim.serial || i >= (zs_sim.channel ? 1 : ZS_SIM_CHANNELS))
		return false;
	memset(out, 0, sizeof *out);
	strcpy(out->name, zs_chans[i].name);
	out->rx_hz = zs_chans[i].hz;
	out->dmr = zs_chans[i].dmr;
	out->in_band = zs_chans[i].in_band;
	out->unavailable = zs_chans[i].unavailable;
	return true;
}
void ui_svc_zone_offer_reject(uint32_t which)
{
	if (which == zs_sim.serial)
		zs_sim.pending = false;
}
bool ui_svc_zone_offer_import(uint32_t which, uint16_t zone)
{
	(void)zone;
	if (!zs_sim.pending || which != zs_sim.serial)
		return false;
	zs_sim.pending = false;
	zs_sim.imports++;
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_ZONE_IMPORTED;
	ev.ok = true;
	strcpy(ev.name, zs_sim.channel ? "Zone 1" : "Club net");
	ev.index = zs_sim.channel ? 1 : (uint16_t)(ZS_SIM_CHANNELS - 1);
	ev.ms = zs_sim.channel ? 0 : 1;
	ui_notify(&ev);
	return true;
}
bool ui_svc_zone_event(uint8_t kind, uint32_t id, ui_event_t *ev) { (void)kind; (void)id; (void)ev; return false; }

bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life)
{
	to_selected();
	if (view.vfo && life != UI_TALK_DEFAULT) {
		vfo_talk = id;		// the VFO's own target, kept with it: nothing to write
		vfo_talk_private = private_call;
		default_target();
		changed();
		return true;
	}
	if (life == UI_TALK_DEFAULT) {
		temp_target = 0;
	} else {
		temp_target = id;
		temp_private = private_call;
		if (life == UI_TALK_PERMANENT) {
			sim_rec.codeplug_writes++;
			temp_target = 0;
			for (uint16_t i = 0; i < N_CONTACTS; i++)
				if (contacts[i].id == id && (contacts[i].type == CONTACT_PRIVATE) == private_call)
					ch_saved.contact = view.ch.contact = (uint16_t)(i + 1);
			if (!view.ch.contact || contacts[view.ch.contact - 1].id != id) {
				temp_target = id;	// not in the contacts: stays temporary in this model
			}
		}
	}
	view.dmr.reply_active = false;
	reply_until = 0;
	default_target();
#if CONFIG_DMR_TRUNK
	// As the radio core: a talkgroup picked or the pick cleared on a trunked channel registers again with it
	// (dmr-trunking.md 11); a private target leaves the registration alone
	if (view.t3.on && view.t3.reg == T3_REG_OK && (life == UI_TALK_DEFAULT || !private_call))
		view.t3.reg = T3_REG_NEEDED;
#endif
	changed();
	return true;
}
bool ui_svc_save_talk_target(uint32_t id, bool private_call)
{
	return view.vfo && ui_svc_talk_to(id, private_call, UI_TALK_TEMPORARY);	// the VFO has no channel to write
}
void ui_svc_focus_target(uint32_t id, bool private_call)
{
	focus_id = id;
	focus_private = private_call;
	view.dmr.focus_id = id;
	view.dmr.focus_private = id != 0 && private_call;
}
bool ui_svc_dmr_timeslot(uint8_t ts)
{
	retune();
	view.dmr.ts = view.ch.timeslot = ts;
	if (view.vfo) {
		vfo_ts = ts;
		changed();
	} else {
		set_temp(0x20);
	}
	return true;
}
bool ui_svc_dmr_color_code(uint8_t cc)
{
	retune();
	view.dmr.cc = view.dmr.rx_cc = view.ch.color_code = cc;
	if (view.vfo) {
		vfo_cc = cc;
		changed();
	} else {
		set_temp(0x40);
	}
	return true;
}
// The VFO's SFR role, as the radio core takes it (radio_sfr_channel): in force in DMR on one frequency
bool ui_svc_vfo_sfr(uint8_t a)
{
	if (!view.vfo)
		return true;	// the radio core refuses it quietly
	bool on = (a & 0x07u) != 0;
	view.ch.sfr_flag1 = on ? 0x02u : 0;
	view.ch.sfr_a = on ? a : 0;
	view.ch.sfr_b = 0;
	bool simplex = view.ch.tx_hz == view.ch.rx_hz || view.ch.tx_hz == 0;
	view.dmr.sfr_role = on && view.ch.mode == RADIO_MODE_DMR && simplex ? (uint8_t)(a & 0x07u) : 0;
	view.dmr.sfr_inbound = (a & 0x20u) != 0;
	changed();
	return true;
}
bool ui_svc_mode(uint8_t mode)
{
	retune();
	view.ch.mode = mode;
	view.dmr.active = mode == RADIO_MODE_DMR;
	if (view.vfo) {
		vfo_mode = mode;
		default_target();
		changed();
	} else {
		set_temp(0x80);
	}
	view_codes();
	return true;
}
bool ui_svc_hear_all(bool on)
{
	to_selected();
	view.dmr.hear_all_latch = on;
	view.dmr.hear_all = on || view.monitor;
	changed();
	return true;
}
bool ui_svc_privacy(bool on)
{
	view.dmr.privacy = on && view.dmr.active;
	changed();
	return view.dmr.privacy == on;
}
bool ui_svc_monitor(bool on) { view.monitor = on; changed(); return true; }
bool ui_svc_vox(bool on)
{
	view.vox_on = on && view.ch.mode == RADIO_MODE_FM;
	changed();
	return true;
}
static const radio_view_t *save_view;	// ui_svc_selected_view: what a save acts on, NULL the radio's view
void ui_svc_selected_view(const radio_view_t *v) { save_view = v; }
bool ui_svc_save_channel(void)
{
	if (sim_hold())
		return sim_held;
	sim_rec.codeplug_writes++;
	ch_saved = view.ch;
	view.temp = 0;
	view.temporary = false;
	changed();
	return true;
}
bool ui_svc_scan(bool on)
{
	view.scan = on ? (view.vfo ? 2 : 1) : 0;	// scan_kind_t: zone, VFO
	changed();
	return true;
}
// Roaming as the radio core does it, without sites to search: roam now "moves" at once
bool ui_svc_roam(uint8_t cmd)
{
#if CONFIG_DMR_ROAMING
	radio_roam_view_t *r = &view.roam;
	switch (cmd) {
	case RROAM_ZONE_OFF: r->zone_on = false; break;
	case RROAM_ZONE_ON: r->zone_on = true; break;
	case RROAM_ZONE_TOGGLE: r->zone_on = !r->zone_on; break;
	case RROAM_NOW:
		if (r->state != RROAM_STATE_OFF) {
			r->roams++;
			r->state = RROAM_STATE_WATCH;
		}
		break;
	case RROAM_LOCK: if (r->state != RROAM_STATE_OFF) r->state = RROAM_STATE_LOCKED; break;
	case RROAM_UNLOCK: if (r->state == RROAM_STATE_LOCKED) r->state = RROAM_STATE_WATCH; break;
	default: break;
	}
	if (!r->zone_on || view.vfo) {
		r->state = RROAM_STATE_OFF;
		r->sites = 0;
	} else if (r->state == RROAM_STATE_OFF) {
		r->state = RROAM_STATE_WATCH;
		r->sites = 3;
		r->rssi_dbm = -92;
	}
	changed();
	return true;
#else
	return false;
#endif
}
static void (*beep_hook)(uint8_t beep, uint32_t now_ms);
void sim_set_beep_hook(void (*hook)(uint8_t beep, uint32_t now_ms)) { beep_hook = hook; }
void ui_svc_beep(uint8_t beep)
{
	sim_rec.beeps++;
	sim_rec.last_beep = beep;
	if (beep_hook != NULL)
		beep_hook(beep, now_ms);
}
void ui_svc_vibrate(uint8_t vibe) { sim_rec.vibes++; sim_rec.last_vibe = vibe; }
static bool ptt_blocked;	// ui_svc_ptt_block: the input layer keeps PTT presses from the radio
void ui_svc_ptt_block(bool blocked) { ptt_blocked = blocked; }
void ui_svc_volume_hold(bool hold) { vol_held = hold; }
void ui_svc_apply(uint8_t id, int32_t value)
{
	if (id == UI_SET_LONG_PRESS_MS)
		sim_rec.long_press_ms = (uint32_t)value;
	else if (id == UI_SET_TOT_S)
		sim_rec.tot_s = (uint32_t)value;
	else if (id == UI_SET_BACKLIGHT_S)
		sim_rec.backlight_s = value;
	else if (id == UI_SET_VFO_STEP) {
		sim_step = value;
		changed();
	}
}
bool ui_svc_scan_skip(void) { radio_req_channel_step(1); return true; }
// Dual watch as the radio core does it with a receiver per channel: the view stays on the selected channel (the
// keys act on it); `tune:a` / `tune:b` move it to a channel, as the alternating receiver does when a call holds it
// Each channel keeps its changes for now while the receiver is on the other (as radio_sm.c's dual_keep)
static uint8_t sim_at = 0xFF;		// the pane the receiver is on
static int8_t hop_next = -1;		// hop:a|b: the pane the receiver moves to just before the next key (-1: none)
static void sim_tune(int pane);
static radio_view_t sim_keep[2];
static uint32_t sim_keep_target[2];
static bool sim_keep_ok[2];
static bool sim_same(const ui_dual_ref_t *a, const ui_dual_ref_t *b)
{
	return a->vfo == b->vfo && a->pos == b->pos && (a->vfo || a->zone == b->zone);
}
bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel)
{
	if (view.scan != 3)
		return false;
	ref[0] = sim_dual[0];
	ref[1] = sim_dual[1];
	*sel = sim_sel;
	return true;
}
bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel)
{
	if (ref == NULL) {
		if (view.scan == 3)
			sim_tune(sim_sel);	// the radio stops on the selected channel
		view.scan = 0;
		sim_keep_ok[0] = sim_keep_ok[1] = false;
		changed();
		return true;
	}
	for (int i = 0; i < 2; i++) {
		if (!ref[i].vfo) {
			zone_t z;
			channel_t c;
			if (!codeplug_zone(ref[i].zone, &z) || ref[i].pos >= z.count ||
			    !codeplug_channel(z.channels[ref[i].pos], &c) || codeplug_kind_trunked(c.kind))
				return false;	// unreadable or trunked: refused, as in ui_svc_radio.c
		}
		if (!sim_same(&sim_dual[i], &ref[i]))
			sim_keep_ok[i] = false;
	}
	sim_dual[0] = ref[0];
	sim_dual[1] = ref[1];
	sim_sel = sel;
	view.dual_sel = sel;
	// As the radio core: the receiver stays where it is when that is one of the two (a new selection alone never
	// retunes), else it tunes the selected one
	ui_dual_ref_t here = { view.vfo, view.zone_index, view.vfo ? view.vfo_index : view.zone_pos };
	if (sim_same(&here, &ref[sel]))
		sim_at = sel;
	else if (sim_same(&here, &ref[!sel]))
		sim_at = (uint8_t)!sel;
	else
		sim_tune(sel);
	view.scan = 3;	// SCAN_DUAL
	changed();
	return true;
}
// The selected channel for a request that acts on it (power, squelch, the monitor, a talk target), as the radio core
static void to_selected(void)
{
	if (view.scan == 3 && sim_at != sim_sel)
		sim_tune(sim_sel);
}
static void sim_tune(int pane)
{
	const ui_dual_ref_t *r = &sim_dual[pane];
	if (sim_at < 2 && view.scan == 3) {
		sim_keep[sim_at] = view;
		sim_keep_target[sim_at] = temp_target;
		sim_keep_ok[sim_at] = true;
	}
	sim_at = (uint8_t)pane;
	if (r->vfo) {
		sim_vfo_use((uint8_t)r->pos);
		sim_vfo(true);
	} else {
		view.vfo = false;
		view.zone_index = r->zone;
		view.zone_pos = r->pos;
		load_channel();
	}
	if (sim_keep_ok[pane]) {
		const radio_view_t *k = &sim_keep[pane];
		view.ch = k->ch;
		view.power = k->power;
		view.squelch = k->squelch;
		view.temp = k->temp;
		view.temporary = k->temporary;
		view.split = k->split;
		view.dmr.hear_all_latch = k->dmr.hear_all_latch;
#if CONFIG_YSF
		view.ysf.rx_dgid = k->ysf.rx_dgid;
		view.ysf.tx_dgid = k->ysf.tx_dgid;
		view.ysf.tx_vw = k->ysf.tx_vw;
#endif
		temp_target = sim_keep_target[pane];
		default_target();
		changed();
	}
}
// receivers:2 makes the radio one with a receiver per dual watch channel; rxa: / rxb: then start a call on A's or
// B's own receiver (the first call is the one heard), rxaend / rxbend end it
static uint8_t sim_receivers = 1;
static ui_dual_rx_t sim_drx[2];
uint8_t ui_svc_receivers(void) { return sim_receivers; }
bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out)
{
	(void)v;
	if (sim_receivers < 2 || pane > 1)
		return false;
	*out = sim_drx[pane];
	return true;
}
bool ui_svc_vfo_get(uint8_t index, channel_t *out)
{
	sim_vfo_t o;
	if (index != view.vfo_index) {
		o = vfo_other;
	} else {
		sim_vfo_get(&o);
	}
	memset(out, 0, sizeof *out);
	strcpy(out->name, "VFO");
	out->rx_hz = o.rx_hz;
	out->tx_hz = o.tx_hz;
	out->rx_tone = o.rx_tone;
	out->tx_tone = o.tx_tone;
	out->bw = o.bw;
	out->mode = o.mode;
	out->color_code = o.cc;
	out->timeslot = o.ts;
	return true;
}

#if CONFIG_M17
static bool sim_m17_same(const radio_m17_context_t *a, const radio_m17_context_t *b)
{
	if (a->is_vfo != b->is_vfo)
		return false;
	return a->is_vfo ? a->vfo_index == b->vfo_index && a->vfo.rx_hz == b->vfo.rx_hz && a->vfo.tx_hz == b->vfo.tx_hz :
		a->stored.zone == b->stored.zone && a->stored.pos == b->stored.pos && a->stored.number == b->stored.number;
}

static m17_chan_t sim_m17_base(const radio_m17_context_t *ctx, const channel_t *ch)
{
	m17_chan_t base = { .dst = M17_ADDR_BROADCAST };
	if (ctx->is_vfo) {
		base.can = sim_m17_vfo_can;
		base.can_squelch = sim_m17_vfo_squelch;
		uint64_t dst = sim_m17_vfo_dst[ctx->vfo_index];
		if (dst != 0)
			base.dst = dst;
	} else {
		m17_chan_load(ctx->stored.number, ch, &base);
	}
	return base;
}

static void sim_m17_text(uint64_t dst, char *out, size_t len)
{
	uint8_t raw[M17_ADDR_BYTES];
	for (int i = M17_ADDR_BYTES - 1; i >= 0; i--) {
		raw[i] = (uint8_t)dst;
		dst >>= 8;
	}
	if (!m17_addr_decode(raw, out, len))
		out[0] = '\0';
}

bool radio_req_m17_talk_to(uint32_t generation, uint64_t dst)
{
	sim_m17_requests++;
	if (sim_m17_queue_fail || sim_m17_queued != 0 || generation == 0)
		return false;
	sim_m17_queued = generation;
	sim_m17_request_dst = dst;
	return true;
}

bool radio_req_m17_vfo_can(uint32_t generation, bool squelch, uint8_t value)
{
	if (!generation || sim_m17_queue_fail || sim_m17_can_queued)
		return false;
	sim_m17_can_queued = generation;
	sim_m17_can_field_squelch = squelch;
	sim_m17_can_value = value;
	return true;
}

static void sim_m17_update(void)
{
	if (!sim_m17_model)
		return;
	radio_m17_context_t tuned = { .is_vfo = view.vfo, .vfo_index = view.vfo_index };
	if (view.vfo) {
		tuned.vfo.rx_hz = view.ch.rx_hz;
		tuned.vfo.tx_hz = view.ch.tx_hz;
	} else {
		tuned.stored.zone = view.zone_index;
		tuned.stored.pos = view.zone_pos;
		tuned.stored.number = view.channel_number;
	}
	radio_m17_context_t ctx = tuned;
	channel_t ch = view.ch;
	if (view.scan == 3 && sim_at != sim_sel) {
		const ui_dual_ref_t *ref = &sim_dual[sim_sel];
		ctx.is_vfo = ref->vfo;
		if (ref->vfo) {
			ctx.vfo_index = (uint8_t)ref->pos;
			ui_svc_vfo_get(ctx.vfo_index, &ch);
			ctx.vfo.rx_hz = ch.rx_hz;
			ctx.vfo.tx_hz = ch.tx_hz;
		} else {
			zone_t z;
			codeplug_zone(ref->zone, &z);
			ctx.stored.zone = ref->zone;
			ctx.stored.pos = ref->pos;
			ctx.stored.number = z.channels[ref->pos];
			codeplug_channel(ctx.stored.number, &ch);
			if (ch.kind == CODEPLUG_KIND_M17)
				ch.mode = RADIO_MODE_M17;
		}
	}
	radio_m17_selected_t *sel = &view.m17_selected;
	bool same = sel->generation != 0 && sim_m17_same(&ctx, &sel->context);
	if (!same || ch.mode != RADIO_MODE_M17 || !m17_radio)
		sim_m17_override = 0;
	if (ch.mode == RADIO_MODE_M17 && m17_radio) {
		m17_chan_t base = sim_m17_base(&ctx, &ch);
		if (!same || sel->base_dst != base.dst) {
			sel->generation = ++sim_m17_generation;
			sel->context = ctx;
			sel->base_dst = base.dst;
			sel->can = base.can;
			changed();
		}
		if (sim_m17_queued == sel->generation) {
			sim_m17_override = sim_m17_request_dst;
			changed();
		}
		if (ctx.is_vfo && sim_m17_can_queued == sel->generation) {
			if (sim_m17_can_field_squelch)
				base.can_squelch = sim_m17_vfo_squelch = sim_m17_can_value != 0;
			else
				base.can = sim_m17_vfo_can = sim_m17_can_value;
		}
		if (sel->can != base.can || sel->can_squelch != base.can_squelch) {
			sel->can = base.can;
			sel->can_squelch = base.can_squelch;
			changed();
		}
		sel->effective_dst = sim_m17_override != 0 ? sim_m17_override : base.dst;
	} else if (sel->generation != 0) {
		*sel = (radio_m17_selected_t){ 0 };
		changed();
	}
	sim_m17_can_queued = 0;
	sim_m17_queued = 0;
	if (view.ch.mode == RADIO_MODE_M17) {
		m17_chan_t base = sim_m17_base(&tuned, &view.ch);
		view.m17.can = base.can;
		sim_m17_text(sel->generation != 0 && sim_m17_same(&tuned, &ctx) ? sel->effective_dst : base.dst,
			view.m17.tx_dst, sizeof view.m17.tx_dst);
	}
}
#endif

#if CONFIG_M17 && CONFIG_M17_PACKET
void ui_svc_m17_msg_summary(ui_m17_msg_summary_t *out)
{
	*out = (ui_m17_msg_summary_t){ .received_seq = m17_seq, .last_received_id = m17_last_id,
		.count = n_m17_inbox };
	for (uint8_t i = 0; i < n_m17_inbox; i++)
		out->unread += m17_inbox[i].m.unread;
}
bool ui_svc_m17_msg_get_at(uint16_t i, uint32_t *id, ui_msg_t *out)
{
	if (i >= n_m17_inbox)
		return false;
	*id = m17_inbox[i].id;
	*out = m17_inbox[i].m;
	out->age_ms = now_ms - m17_inbox[i].at;
	return true;
}
static int m17_msg_index(uint32_t id)
{
	for (uint8_t i = 0; i < n_m17_inbox; i++)
		if (m17_inbox[i].id == id)
			return i;
	return -1;
}
bool ui_svc_m17_msg_get(uint32_t id, ui_msg_t *out)
{
	int i = m17_msg_index(id);
	uint32_t copied_id;
	return i >= 0 && ui_svc_m17_msg_get_at((uint16_t)i, &copied_id, out);
}
bool ui_svc_m17_msg_read(uint32_t id)
{
	int i = m17_msg_index(id);
	if (i < 0)
		return false;
	m17_inbox[i].m.unread = false;
	return true;
}
bool ui_svc_m17_msg_delete(uint32_t id)
{
	int i = m17_msg_index(id);
	if (i < 0)
		return false;
	memmove(&m17_inbox[i], &m17_inbox[i + 1], (n_m17_inbox - (unsigned)i - 1u) * sizeof m17_inbox[0]);
	n_m17_inbox--;
	return true;
}
bool ui_svc_m17_msg_send(const char *call, const char *text)
{
	char utf8[sizeof sim_rec.m17_body];
	size_t n;

	if (sim_m17_slot) {
		sim_m17_slot = false;
		return false;
	}
	if (sim_m17_pending || text == NULL || text[0] == '\0')
		return false;
	n = m17_text_from_display(text, utf8, sizeof utf8);
	if (n == 0)
		return false;
	sim_m17_pending = true;
	sim_m17_result = 0;
	sim_rec.m17_queued++;
	sim_rec.m17_pending = 1;
	snprintf(sim_rec.m17_dest, sizeof sim_rec.m17_dest, "%s", call != NULL ? call : "");
	snprintf(sim_rec.m17_body, sizeof sim_rec.m17_body, "%s", utf8);
	snprintf(sim_rec.m17_via, sizeof sim_rec.m17_via, "m17");
	return true;
}
void ui_svc_m17_msg_poll(void)
{
	ui_event_t ev;

	if (!sim_m17_pending || sim_m17_result == 0)
		return;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_M17_SENT;
	ev.ok = sim_m17_result == RADIO_M17_MSG_TX_SENT;
	ev.index = sim_m17_result;
	snprintf(ev.name, sizeof ev.name, "%s", sim_rec.m17_dest);
	sim_m17_pending = false;
	sim_m17_result = 0;
	sim_rec.m17_pending = 0;
	sim_rec.m17_done++;
	ui_notify(&ev);
}
static void add_m17_message(const char *call, const char *text, bool cut)
{
	if (n_m17_inbox == 4)
		n_m17_inbox--;
	memmove(&m17_inbox[1], &m17_inbox[0], n_m17_inbox * sizeof m17_inbox[0]);
	n_m17_inbox++;
	memset(&m17_inbox[0], 0, sizeof m17_inbox[0]);
	m17_inbox[0].id = ++m17_last_id;
	m17_seq++;
	m17_inbox[0].at = now_ms;
	m17_inbox[0].m.via = UI_MSG_VIA_M17;
	m17_inbox[0].m.unread = true;
	m17_inbox[0].m.cut = cut;
	snprintf(m17_inbox[0].m.call, sizeof m17_inbox[0].m.call, "%s", call);
	snprintf(m17_inbox[0].m.text, sizeof m17_inbox[0].m.text, "%s", text);
}
#endif

uint16_t ui_svc_msg_count(void) { return n_inbox; }
uint16_t ui_svc_msg_unread(void)
{
	uint16_t n = 0;
	for (uint16_t i = 0; i < n_inbox; i++)
		n += inbox[i].m.unread;
	return n;
}
uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out)
{
	if (i >= n_inbox)
		return 0;
	if (out != NULL) {
		*out = inbox[i].m;
		out->age_ms = now_ms - inbox[i].at;
	}
	return inbox[i].id;
}
int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read)
{
	for (uint16_t i = 0; i < n_inbox; i++) {
		if (inbox[i].id == id) {
			if (mark_read)
				inbox[i].m.unread = false;
			(void)ui_svc_msg_get(i, out);
			return i;
		}
	}
	return -1;
}
bool ui_svc_msg_delete(uint16_t id)
{
	int i = ui_svc_msg_find(id, NULL, false);
	if (i < 0)
		return false;
	memmove(&inbox[i], &inbox[i + 1], (n_inbox - i - 1u) * sizeof inbox[0]);
	n_inbox--;
	return true;
}
bool ui_svc_msg_send(uint32_t dst, bool group, const char *text)
{
	(void)group;
	sim_rec.messages_sent++;
	strncpy(sim_rec.last_text, text, sizeof sim_rec.last_text - 1);
	sim_rec.tx_id = dst;
	return true;
}
bool ui_svc_msg_reply(uint16_t id, const char *text)
{
	int i = ui_svc_msg_find(id, NULL, false);
	return i >= 0 && ui_svc_msg_send(inbox[i].m.src, false, text);
}
bool ui_svc_aprs_send_message(const char *to, const char *text, uint8_t flags)
{
	if (to[0] == '\0')
		return false;
	sim_rec.messages_sent++;
	strncpy(sim_rec.last_aprs_to, to, sizeof(sim_rec.last_aprs_to) - 1);
	strncpy(sim_rec.last_text, text, sizeof(sim_rec.last_text) - 1);
	sim_rec.last_aprs_flags = flags;
	return true;
}
bool ui_svc_radio_check(uint32_t id) { sim_rec.radio_checks++; check_id = id; check_due = now_ms + 800; return true; }
bool ui_svc_call_alert(uint32_t id) { (void)id; sim_rec.call_alerts++; return true; }
// A GPS + BeiDou receiver near Boston with a 3D fix: 9 of 14 satellites used
static const ui_gps_sat_t sim_sats[] = {
	{ UI_GNSS_GPS, 2, 62, 44, 48, true }, { UI_GNSS_GPS, 5, 35, 40, 120, true },
	{ UI_GNSS_GPS, 12, 18, 31, 210, true }, { UI_GNSS_GPS, 15, 74, 47, 300, true },
	{ UI_GNSS_GPS, 18, 8, 18, 330, false }, { UI_GNSS_GPS, 24, 41, 38, 260, true },
	{ UI_GNSS_GPS, 29, 5, 0, 160, false }, { UI_GNSS_BEIDOU, 6, 52, 36, 80, true },
	{ UI_GNSS_BEIDOU, 9, 27, 33, 190, true }, { UI_GNSS_BEIDOU, 16, 13, 22, 20, false },
	{ UI_GNSS_BEIDOU, 23, 66, 42, 140, true }, { UI_GNSS_BEIDOU, 35, 30, 29, 240, true },
	{ UI_GNSS_GLONASS, 7, 22, 0, 100, false }, { UI_GNSS_GALILEO, 11, 15, 15, 280, false },
};
#define SIM_SATS	(sizeof(sim_sats) / sizeof(sim_sats[0]))

#if CONFIG_BT
// The Bluetooth service (core/bt/bt.h) as the UI sees it. "bt:none" (the default): no module; "bt:off": a module, the
// setting off; "bt:serial": a serial bridge (hal_bt_t.serial_only); "bt:on": a module that is set up, a headset linked and a PTT button paired; a search finds a car kit,
// a phone and a device without a name. Connect links and pairs, Forget unpairs. "bt:ask": as on, and a device the
// user didn't pair has linked: the question waits. "bt:empty": as on, but the first search finds nothing. "bt:ask-next": the question is now about another device. "bt:data-off" / "bt:data-on": the module's serial data gone or back
#include "bt/bt.h"
#define SIM_BT_MAX	8u
static struct {
	bool present, host_link, asking, serial_only, empty_once, no_data;
	hal_bt_peer_t found[4], linked[3], paired[SIM_BT_MAX];
	uint8_t n_found, n_linked, n_paired, gen;
	char name[HAL_BT_NAME_MAX + 1], pin[HAL_BT_PIN_MAX + 1];
} sim_bt;

static hal_bt_peer_t sim_bt_peer(uint8_t last, uint8_t kind, const char *name)
{
	hal_bt_peer_t p;
	memset(&p, 0, sizeof p);
	static const uint8_t a[6] = { 0x00, 0x1A, 0x7D, 0xDA, 0x71, 0x00 };
	memcpy(p.addr, a, 6);
	p.addr[5] = last;
	p.kind = kind;
	snprintf(p.name, sizeof p.name, "%s", name);
	return p;
}

static void sim_bt_reset(const char *mode)
{
	memset(&sim_bt, 0, sizeof sim_bt);
	if (strcmp(mode, "none") == 0)
		return;
	sim_bt.present = true;
	sim_bt.serial_only = strcmp(mode, "serial") == 0;
	snprintf(sim_bt.name, sizeof sim_bt.name, "N0CALL radio");
	snprintf(sim_bt.pin, sizeof sim_bt.pin, "1234");
	const bool ask = strcmp(mode, "ask") == 0 || strcmp(mode, "ask-unnamed") == 0;
	sim_bt.empty_once = strcmp(mode, "empty") == 0;
	if (strcmp(mode, "on") == 0 || ask || sim_bt.empty_once) {
		sim_bt.paired[0] = sim_bt.linked[0] = sim_bt_peer(1, HAL_BT_KIND_HEADSET, "Headset H5");
		sim_bt.paired[1] = sim_bt_peer(2, HAL_BT_KIND_PTT, "");
		for (uint8_t i = 0; i < 2u; i++) {
			sim_bt.paired[i].uses = bt_kind_uses(sim_bt.paired[i].kind);
			sim_bt.paired[i].flags = BT_PEER_AUTO;
		}
		sim_bt.n_paired = 2;
		sim_bt.n_linked = 1;
	}
	if (ask) {	// ask-unnamed: a device that gave no name, only a profile word
		sim_bt.linked[sim_bt.n_linked++] = mode[3] == '\0' ? sim_bt_peer(9, HAL_BT_KIND_PHONE, "Stranger") :
									sim_bt_peer(9, HAL_BT_KIND_OTHER, "");
		sim_bt.asking = true;
	}
}

static uint8_t sim_bt_copy(const hal_bt_peer_t *list, uint8_t n, hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	uint8_t k = 0;
	for (uint8_t i = first; i < n && k < max; i++)
		out[k++] = list[i];
	return k;
}

static int sim_bt_find(const hal_bt_peer_t *list, uint8_t n, const uint8_t *addr)
{
	for (uint8_t i = 0; i < n; i++)
		if (memcmp(list[i].addr, addr, 6) == 0)
			return i;
	return -1;
}

static void sim_bt_drop(hal_bt_peer_t *list, uint8_t *n, int i)
{
	if (i < 0)
		return;
	(*n)--;
	memmove(&list[i], &list[i + 1], (size_t)(*n - i) * sizeof list[0]);
}

bool bt_present(void) { return sim_bt.present; }
bool bt_serial_only(void) { return sim_bt.serial_only; }
bool bt_lacks(uint8_t cap) { return cap == HAL_BT_CAP_DATA && sim_bt.no_data; }
void bt_status(hal_bt_status_t *st)
{
	memset(st, 0, sizeof *st);
	if (!sim_bt.present)
		return;
	st->present = true;
	st->state = ui_svc_setting_get(UI_SET_BLUETOOTH) ? HAL_BT_ON : HAL_BT_OFF;
	st->links = sim_bt.n_linked;
	st->link_gen = sim_bt.gen;
	snprintf(st->name, sizeof st->name, "%s", sim_bt.name);
	snprintf(st->pin, sizeof st->pin, "%s", sim_bt.pin);
}
uint8_t bt_found(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return sim_bt_copy(sim_bt.found, sim_bt.n_found, out, first, max);
}
uint8_t bt_linked(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return sim_bt_copy(sim_bt.linked, sim_bt.n_linked, out, first, max);
}
uint8_t bt_paired(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return sim_bt_copy(sim_bt.paired, sim_bt.n_paired, out, first, max);
}
bool bt_is_paired(const uint8_t addr[6]) { return sim_bt_find(sim_bt.paired, sim_bt.n_paired, addr) >= 0; }
bool bt_scan(bool ptt_button)
{
	if (!sim_bt.present)
		return false;
	sim_bt.n_linked = 0;	// a search ends the links, as on the module
	if (sim_bt.empty_once) {
		sim_bt.empty_once = false;
		sim_bt.n_found = 0;
	} else if (!ptt_button) {
		sim_bt.found[0] = sim_bt_peer(3, HAL_BT_KIND_CAR, "Car kit");
		sim_bt.found[1] = sim_bt_peer(4, HAL_BT_KIND_PHONE, "Phone");
		sim_bt.found[2] = sim_bt_peer(5, HAL_BT_KIND_HEADPHONES, "");
		sim_bt.n_found = 3;
	}
	return true;
}
bool bt_connect(const hal_bt_peer_t *p)
{
	if (!sim_bt.present || sim_bt.n_linked >= 2)
		return false;
	if (sim_bt_find(sim_bt.linked, sim_bt.n_linked, p->addr) < 0)
		sim_bt.linked[sim_bt.n_linked++] = *p;
	if (!bt_is_paired(p->addr) && sim_bt.n_paired < SIM_BT_MAX)
		sim_bt.paired[sim_bt.n_paired++] = *p;
	sim_bt.gen++;
	return true;
}
bool bt_disconnect(const hal_bt_peer_t *p)
{
	if (p == NULL)
		sim_bt.n_linked = 0;
	else
		sim_bt_drop(sim_bt.linked, &sim_bt.n_linked, sim_bt_find(sim_bt.linked, sim_bt.n_linked, p->addr));
	return true;
}
bool bt_ends_alone(const hal_bt_peer_t *p)
{
	for (uint8_t i = 0; i < sim_bt.n_linked; i++)
		if (memcmp(sim_bt.linked[i].addr, p->addr, 6) != 0 &&
		    (sim_bt.linked[i].kind == HAL_BT_KIND_PTT) == (p->kind == HAL_BT_KIND_PTT))
			return false;
	return true;
}
bool bt_forget(const hal_bt_peer_t *p)
{
	if (bt_ends_alone(p))
		bt_disconnect(p);
	sim_bt_drop(sim_bt.paired, &sim_bt.n_paired, sim_bt_find(sim_bt.paired, sim_bt.n_paired, p->addr));
	return true;
}
bool bt_forget_all(void)
{
	sim_bt.n_linked = 0;
	sim_bt.n_paired = 0;
	return true;
}
bool bt_set_name(const char *name) { snprintf(sim_bt.name, sizeof sim_bt.name, "%s", name); return true; }
bool bt_set_pin(const char *pin) { snprintf(sim_bt.pin, sizeof sim_bt.pin, "%s", pin); return true; }
void bt_apply(void) {}
bool bt_host_link(void) { return sim_bt.host_link; }
void bt_set_host_link(bool on) { sim_bt.host_link = on; }
void bt_tick(void) {}
#if CONFIG_BT01
uint8_t bt_mic_view(const radio_view_t *v, uint8_t brightness) { (void)v; (void)brightness; return 0; }
#endif
bool bt_set_uses(const uint8_t addr[6], uint8_t uses, uint8_t flags)
{
	int i = sim_bt_find(sim_bt.paired, sim_bt.n_paired, addr);
	if (i < 0)
		return false;
	sim_bt.paired[i].uses = uses;
	sim_bt.paired[i].flags = flags;
	return true;
}
bool bt_pair_request(hal_bt_peer_t *p)
{
	if (sim_bt.asking && p != NULL)
		*p = sim_bt.linked[sim_bt.n_linked - 1u];
	return sim_bt.asking;
}
bool bt_pair_answer(const uint8_t addr[6], uint8_t how)
{
	if (!sim_bt.asking || memcmp(addr, sim_bt.linked[sim_bt.n_linked - 1u].addr, 6) != 0)
		return false;
	sim_bt.asking = false;
	hal_bt_peer_t p = sim_bt.linked[sim_bt.n_linked - 1u];
	if (how == BT_PAIR_NO)
		return bt_disconnect(&p);
	p.uses = (uint8_t)(bt_kind_uses(p.kind) | (how == BT_PAIR_HOST ? HAL_BT_USE_HOST : 0u));
	sim_bt.host_link |= how == BT_PAIR_HOST;
	sim_bt.paired[sim_bt.n_paired++] = p;
	return true;
}
#endif

// "gps:none" / "gps:off" / "gps:search" / "gps:fix": the board has no GPS or one (CAP_GPS and its hooks), the GPS
// setting off or on, so the status strip shows the GPS icon hollow, solid, or solid with a fix. Without the token the board has none and the strip
// none, but the Position screens still read the fix below
enum { SIM_GPS_NONE, SIM_GPS_SEARCH, SIM_GPS_FIX };
static uint8_t sim_gps;
static const hal_gps_t sim_gps_hal;	// every hook NULL: fitted, always on

bool ui_svc_position(ui_position_t *out)
{
	memset(out, 0, sizeof(*out));
	out->fix = sim_gps != SIM_GPS_SEARCH;
	out->sats = 9;
	out->lat_e7 = 423601000;
	out->lon_e7 = -710589000;
	out->alt_m = 43;
	out->alt_ok = true;
	out->mode = 3;
	out->in_view = SIM_SATS;
	out->hdop10 = 9;
	out->speed_kmh = 4;
	out->course = 45;
	out->utc_hms = 123519;
	return true;
}

#if CONFIG_SATELLITE_TLE
static uint8_t sim_satellite_selected;
static bool sim_satellite_predicting;
static bool sim_satellite_no_passes;
static bool sim_satellite_stop_fails;
static bool sim_satellite_path_pending;
static bool sim_satellite_los_pending;
static bool sim_satellite_future_pass;
static bool sim_satellite_empty;
static uint16_t sim_satellite_tle_age_days;
static uint32_t sim_satellite_test_id_offset;
static const char *const sim_satellite_names[] = { "ISS", "NOAA 19", "SO-50", "AO-91", "AO-123" };
static const uint32_t sim_satellite_catalog_ids[] = { 25544u, 33591u, 27607u, 43017u, 58421u };
static const uint16_t sim_satellite_eta_minutes[] = { 14u, 36u, 53u, 71u, 96u };
static const uint8_t sim_satellite_max_elevations[] = { 36u, 21u, 35u, 41u, 17u };

uint8_t ui_svc_satellite_count(void)
{
	return sim_satellite_empty ? 0u : (uint8_t)(sizeof(sim_satellite_names) / sizeof(sim_satellite_names[0]));
}

bool ui_svc_satellite_get(uint8_t index, satellite_record_t *record)
{
	if (index >= ui_svc_satellite_count() || record == NULL)
		return false;
	memset(record, 0, sizeof(*record));
	record->catalog_id = sim_satellite_catalog_ids[index];
	record->flags = index == 2u ? SATELLITE_RECORD_NEEDS_ARM : 0u;
	strcpy(record->name, sim_satellite_names[index]);
	record->name_length = (uint8_t)strlen(record->name);
	return true;
}

bool ui_svc_satellite_summary(uint8_t index, satellite_record_brief_t *summary)
{
	if (index >= ui_svc_satellite_count() || summary == NULL)
		return false;
	memset(summary, 0, sizeof(*summary));
	summary->catalog_id = sim_satellite_catalog_ids[index] +
		(sim_satellite_tle_age_days >= 14u ? sim_satellite_test_id_offset : 0u);
	summary->flags = index == 2u ? SATELLITE_RECORD_NEEDS_ARM : 0u;
	summary->epoch = 0u;
	summary->name_length = (uint8_t)strlen(sim_satellite_names[index]);
	memcpy(summary->name, sim_satellite_names[index], summary->name_length);
	return true;
}

bool ui_svc_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary)
{
	return ui_svc_satellite_summary(record_index, summary);
}

bool ui_svc_satellite_oldest_tle_epoch(uint32_t *epoch)
{
	if (epoch == NULL || sim_satellite_empty)
		return false;
	*epoch = 0u;
	return true;
}

bool ui_svc_satellite_tle_age(uint32_t epoch, uint16_t *age_days)
{
	(void)epoch;
	if (age_days == NULL)
		return false;
	*age_days = sim_satellite_tle_age_days;
	return true;
}

uint32_t ui_svc_satellite_generation(void)
{
	return sim_satellite_test_id_offset;
}

uint8_t ui_svc_satellite_selected(void)
{
	return sim_satellite_selected;
}

bool ui_svc_satellite_select(uint8_t index)
{
	if (index >= ui_svc_satellite_count())
		return false;
	sim_satellite_selected = index;
	return true;
}

bool ui_svc_satellite_track(bool enabled, uint8_t index)
{
	if (!enabled && sim_satellite_stop_fails)
		return false;
	if (enabled && index >= ui_svc_satellite_count())
		return false;
	if (enabled)
		sim_satellite_selected = index;
	if (enabled && view.scan != 0) {	// as the satellite service: refused, and the reason stays until the next request
		satellite_view.tracking = (radio_satellite_tracking_view_t){ .index = index,
			.status = view.scan == 3 ? SATELLITE_TRACKING_DUAL_WATCH_ON : SATELLITE_TRACKING_SCAN_ON };
		return true;
	}
	satellite_view.tracking.tracking = enabled;
	satellite_view.tracking.index = index;
	satellite_view.tracking.status = enabled ? (sim_satellite_path_pending || sim_satellite_future_pass ? 2u : 3u) : 0u;
	satellite_view.tracking.nominal_rx_hz = enabled ? 145000000u : 0u;
	satellite_view.tracking.nominal_tx_hz = enabled ? 435000000u : 0u;
	satellite_view.tracking.rx_offset_hz = enabled ? -1200 : 0;
	satellite_view.tracking.tx_offset_hz = enabled ? 3600 : 0;
	return true;
}

bool ui_svc_satellite_view(radio_satellite_view_t *pass)
{
	if (pass == NULL)
		return false;
	*pass = satellite_view;
	pass->valid = satellite_view.tracking.tracking && !sim_satellite_path_pending;
	pass->visible_now = satellite_view.tracking.tracking && !sim_satellite_path_pending && !sim_satellite_future_pass;
	pass->los_known = satellite_view.tracking.tracking && !sim_satellite_los_pending;
	pass->aos_in_s = satellite_view.tracking.tracking && sim_satellite_future_pass ? 61u : 0u;
	pass->los_in_s = satellite_view.tracking.tracking ? (sim_satellite_future_pass ? 121u :
			sim_satellite_los_pending ? 0u : 5500u) : 0u;
	pass->maximum_elevation_tenths = satellite_view.tracking.tracking ? 360u : 0u;
	pass->elevation_tenths = satellite_view.tracking.tracking ? 330 : 0;
	return true;
}

void ui_svc_satellite_arm(void) { }

bool ui_svc_satellite_scan(bool enabled)
{
	(void)enabled;
	return true;
}

void ui_svc_satellite_poll(void) { }

void ui_svc_satellite_scan_state(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes)
{
	if (status != NULL) *status = sim_satellite_predicting ? RADIO_SAT_SCAN_RUNNING : RADIO_SAT_SCAN_COMPLETE;
	if (completed != NULL) *completed = sim_satellite_predicting ? 2u : ui_svc_satellite_count();
	if (total != NULL) *total = ui_svc_satellite_count();
	if (passes != NULL) *passes = sim_satellite_predicting || sim_satellite_no_passes ? 0u : ui_svc_satellite_count();
}

bool ui_svc_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass)
{
	if (rank >= ui_svc_satellite_count() || pass == NULL)
		return false;
	pass->record_index = rank;
	pass->aos_minutes = sim_satellite_eta_minutes[rank];
	pass->maximum_elevation_deg = sim_satellite_max_elevations[rank];
	pass->visible_now = false;
	return true;
}

bool ui_svc_satellite_path(satellite_path_view_t *path)
{
	if (path == NULL)
		return false;
	memset(path, 0, sizeof(*path));
	if (!satellite_view.tracking.tracking || sim_satellite_path_pending)
		return false;
	const uint16_t points[] = {
		satellite_path_pack(180u, 0u), satellite_path_pack(160u, 8u),
		satellite_path_pack(140u, 18u), satellite_path_pack(120u, 28u),
		satellite_path_pack(100u, 35u), satellite_path_pack(80u, 36u),
		satellite_path_pack(60u, 33u), satellite_path_pack(40u, 26u),
		satellite_path_pack(24u, 18u), satellite_path_pack(12u, 8u),
		satellite_path_pack(0u, 0u),
	};
	memcpy(path->points, points, sizeof(points));
	path->count = sizeof(points) / sizeof(points[0]);
	path->azimuth_deg = 60u;
	return true;
}

bool ui_svc_satellite_replace(uint8_t index, const satellite_tle_lines_t *lines)
{
	return index == 0u && lines != NULL;
}

bool ui_svc_satellite_update_busy(void)
{
	return false;
}
#endif

// The board's GPS and the setting, as stored (the menu's change counts at once)
uint8_t ui_svc_gps_power(void)
{
	return sim_gps == SIM_GPS_NONE ? UI_GPS_POWER_NONE :
	       ui_svc_setting_get(UI_SET_GPS) != 0 ? UI_GPS_POWER_ON : UI_GPS_POWER_OFF;
}

bool ui_svc_gps_sat(uint8_t i, ui_gps_sat_t *out)
{
	if (i >= SIM_SATS)
		return false;
	*out = sim_sats[i];
	return true;
}
static bool emergency_on;
bool ui_svc_emergency(bool on) { emergency_on = on; return true; }
bool ui_svc_emergency_active(void) { return emergency_on; }
bool ui_svc_factory_reset(void) { return true; }

// The crash log (ui_svc.h): "crash:on" a record from before this start nobody has seen, "crash:ask" / "crash:auto"
// the same with the report's mode and the first contact (USA, TG 3100) as its target. A report goes at once;
// "crashtx:refuse" makes the next sends fail to start (one still going), "crashtx:fail" makes them end failed
enum { CRASH_TX_SIM_OK, CRASH_TX_SIM_REFUSE, CRASH_TX_SIM_FAIL };
static struct { bool have, seen, sent; uint8_t tx, tx_mode; unsigned sends; } crash_sim;
bool ui_svc_crash_get(ui_crash_t *out)
{
	if (!crash_sim.have)
		return false;
	memset(out, 0, sizeof *out);
	out->seen = crash_sim.seen;
	out->sent = crash_sim.sent;
	out->count = 2;
	out->uptime_ms = 754000;
	out->build = 0x34c825a6u;
	strcpy(out->summary, "Fault 3 at 0802C4A9 in radio");
	return true;
}
void ui_svc_crash_seen(void) { crash_sim.seen = true; }
void ui_svc_crash_clear(void) { crash_sim.have = false; }
bool ui_svc_crash_send(void)
{
	if (!crash_sim.have || ui_svc_setting_get(UI_SET_CRASH_CONTACT) <= 0 || crash_sim.tx_mode == CRASH_TX_SIM_REFUSE)
		return false;
	crash_sim.sends++;
	crash_sim.tx = UI_CRASH_TX_QUEUED;
	return true;
}
uint8_t ui_svc_crash_tx_state(void)
{
	if (crash_sim.tx == UI_CRASH_TX_QUEUED) {
		if (crash_sim.tx_mode == CRASH_TX_SIM_FAIL) {
			crash_sim.tx = UI_CRASH_TX_FAILED;
		} else {
			crash_sim.tx = UI_CRASH_TX_OK;
			crash_sim.sent = crash_sim.seen = true;
		}
	}
	return crash_sim.tx;
}

static void add_message(uint32_t src, const char *text)
{
	if (n_inbox == 8)
		n_inbox--;
	memmove(&inbox[1], &inbox[0], n_inbox * sizeof inbox[0]);
	n_inbox++;
	memset(&inbox[0], 0, sizeof inbox[0]);
	if (++last_msg_id > DMR_DATA_INBOX_ID_MAX)
		last_msg_id = 1;
	inbox[0].id = last_msg_id;
	inbox[0].m.src = src;
	inbox[0].m.unread = true;
	inbox[0].at = now_ms;
	strcpy(inbox[0].m.name, contact_name(src, false));
	strncpy(inbox[0].m.text, text, UI_MSG_TEXT_MAX);
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_MESSAGE;
	ev.id = src;
	ev.index = 0;
	strcpy(ev.name, inbox[0].m.name);
	strncpy(ev.text, text, sizeof ev.text - 1);
	ui_notify(&ev);
}

// ---------------- time, keys, scripts ----------------

static int presses;
static sim_map_t cur_map;
static const char *shot_dir, *shot_prefix;
int sim_presses(void) { return presses; }
void sim_count_reset(void) { presses = 0; }
void sim_set_shot_dir(const char *dir, const char *prefix) { shot_dir = dir; shot_prefix = prefix; }
static void (*tick_hook)(uint32_t now_ms);
void sim_set_tick_hook(void (*hook)(uint32_t now_ms)) { tick_hook = hook; }

static void step(void)
{
	now_ms += TICK_MS;
#if CONFIG_M17
	sim_m17_update();
#if CONFIG_M17_PACKET
	if (sim_m17_tx_fit)
		view.m17.fit = (uint16_t)(AIR_FIT_RX | AIR_FIT_TX);
	if (sim_m17_rx_only)
		view.ch.rx_only = true;
#endif
#endif
	if (view.state == RS_TX)
		view.tx_elapsed_ms += TICK_MS;
	if (ptt_up_at && now_ms >= ptt_up_at) {
		ptt_up_at = 0;
		input_event_t ev = { ACT_PTT, GESTURE_UP, 0 };
		ui_app_key(&ev);
		ptt(false);
	}
	if (view.dmr.reply_active && view.state != RS_TX && reply_until) {
		if (now_ms >= reply_until) {
			view.dmr.reply_active = false;
			reply_until = 0;
			default_target();
			changed();
		} else {
			uint8_t s = (uint8_t)((reply_until - now_ms + 999u) / 1000u);
			if (s != view.dmr.reply_s) {
				view.dmr.reply_s = s;
				changed();
			}
		}
	}
	if (check_due && now_ms >= check_due) {
		check_due = 0;
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = UI_EV_RADIO_CHECK;
		ev.ok = true;
		ev.id = check_id;
		ev.ms = 800;
		strcpy(ev.name, contact_name(check_id, false));
		ui_notify(&ev);
	}
	view.hotspot = hotspot_on;
	view.hs_power = view.power;	// as the radio core with the host's RF level at its default (FF)
	if (ui_app_tick(&view, now_ms))
		ui_app_draw();
	if (tick_hook != NULL)
		tick_hook(now_ms);
}

static void advance(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += TICK_MS)
		step();
}

#if CONFIG_DMR_AES
static bool sim_aes_keys;	// aeskeys

// The codeplug's AES keys as ui_svc_storage.c steps them: system 3 (index 2), PI key IDs 0 and 7, then none
void ui_svc_next_aes_key(channel_t *c)
{
	static const uint16_t refs[] = { 1, 8 };	// key ID + 1
	unsigned i = 0;

	if (c->kind == CODEPLUG_KIND_DMR_AES)
		while (i < 2 && refs[i] <= c->aes_ref)
			i++;
	if (!sim_aes_keys || i == 2) {
		c->kind = CODEPLUG_KIND_NONE;
		c->system = CODEPLUG_SYSTEM_NONE;
		c->aes_ref = 0;
		return;
	}
	c->kind = CODEPLUG_KIND_DMR_AES;
	c->system = 2;
	c->aes_ref = refs[i];
}
#endif

void sim_reset(const sim_geom_t *g, sim_map_t map)
{
	emergency_on = false;
	sim_foreign = sim_held = false;
	disp.width = g->w;
	disp.height = g->h;
	disp.bpp = g->bpp;
	disp.inset_left = disp.inset_right = g->inset;
	disp.inset_top = disp.inset_bottom = g->inset_tb;
	disp.fb_safe_area = g->safe;
	disp.fill_insets = d_fill_insets;
	font_aa_on = g->aa;
	font_big_on = g->big;
	worst = false;
	full_contacts = 0;
	full_solid = false;
	full_channels = false;
	layout_reset();
	board.keymap = maps[map].m;
	board.keymap_len = maps[map].n;
	board.side_keys = maps[map].side;
	board.side_key_names = maps[map].names;
	board.side_key_count = maps[map].side_n;
	board.caps = maps[map].caps;
	board.gps = NULL;
	sim_gps = SIM_GPS_NONE;
#if CONFIG_BT
	sim_bt_reset("none");
#endif
	board.bands = bands;
	board.band_count = sizeof bands / sizeof bands[0];
	board.power_count = sizeof power_names / sizeof power_names[0];
	board.power_default = 4;
	power.supply_mv = NULL;
	board.variant_mismatch = NULL;
	board.diag_line = NULL;
	// The MD-9600's panel names its QUICK and CONTEXT keys in the hints
	board.quick_label = map == SIM_MAP_P ? "P1" : NULL;
	board.context_label = map == SIM_MAP_P ? "P2" : NULL;
	cur_map = map;
	gfx_init(&disp);
	gfx_invalidate();
	ui_layout_init();
	memset(&view, 0, sizeof view);
	memset(&sim_rec, 0, sizeof sim_rec);
#if CONFIG_DMR_AES
	sim_aes_keys = false;
#endif
#if CONFIG_SATELLITE_TLE
	sim_satellite_predicting = false;
	sim_satellite_no_passes = false;
	sim_satellite_stop_fails = false;
	sim_satellite_path_pending = false;
	sim_satellite_los_pending = false;
	sim_satellite_future_pass = false;
	sim_satellite_empty = false;
	sim_satellite_tle_age_days = 1u;
	memset(&satellite_view, 0, sizeof satellite_view);
#endif
	vfo_mode = RADIO_MODE_FM;	// a fresh VFO
	vfo_cc = vfo_ts = 1;
	vfo_bw = RADIO_BW_25K;
	vfo_rx_hz = vfo_tx_hz = 146520000;
	sim_receivers = 1;
	memset(sim_drx, 0, sizeof sim_drx);
	vfo_rx_tone = vfo_tx_tone = (subtone_t){ TONE_NONE, 0 };
	vfo_talk = 0;
	vfo_talk_private = false;
	vfo_other = (sim_vfo_t){ RADIO_MODE_FM, 1, 1, RADIO_BW_25K, 146520000, 146520000, 0, { TONE_NONE, 0 },
				 { TONE_NONE, 0 }, false };
	view.vfo_step_hz = 12500;
	view.tot_s = 180;
	view.rssi_dbm = -95;
	view.source = CODEPLUG_OPENFW;
	view.dmr.own_id = 9996543;
	view.zone_index = 0;
	view.zone_pos = 2;	// 3 COUNTY DMR
	n_inbox = 0;
	last_msg_id = 0;
#if CONFIG_M17 && CONFIG_M17_PACKET
	n_m17_inbox = 0;
	m17_seq = 0;
	m17_last_id = 65536u;
	m17_messages = false;
	sim_m17_tx_fit = sim_m17_rx_only = sim_m17_nocall = sim_m17_slot = false;
	sim_m17_pending = false;
	sim_m17_result = 0;
#endif
	hotspot_on = rx_on = usb_net = usb_up = false;
#if CONFIG_FOTA
	fota_sim = fota_pct = 0;
	fota_step = 0;
#endif
	board.netif = &sim_netif;
	aprs_sim_reset();
#if CONFIG_DMR_TRUNK
	t3_tagged = false;
	memset(&view.t3, 0, sizeof view.t3);
	t3_dial_digits[0] = t3_cli_digits[0] = 0;
#endif
	n_edits = 0;
	n_ct_edits = 0;
	sim_m17_ct = false;
	sim_late[UI_SET_POS_FIXED_ALT - UI_SET_RAM_COUNT] = POSITION_ALT_NONE;	// no altitude, as a radio starts
	sim_names_reset();
	sim_cp_serial = (sim_serial_epoch += 1000u);	// never the same twice: the UI caches names by it
	sim_cp_insert = false;
	sim_cp_deleted = 0;
	sim_ch_bad = 0;
	memset(sim_zone_size, 0, sizeof sim_zone_size);
	sim_zones_edited = false;
	sim_zn = 0;
#if CONFIG_BENCH_DIAG && CONFIG_P25
	p25_pattern = 0;
#endif
	focus_id = 0;
	check_due = 0;
	ptt_up_at = 0;
	battery = 84;
	sim_charging = false;
	now_ms = 1000;
	load_channel();
	soft_volume = false;
	no_sms = false;
	view.volume = -1;	// no level passed on yet (power-up)
	view.volume_b = -1;	// one knob, until a "knobb" token
	view.volume_src = RVOL_KNOB;
	bcast_rx = false;
	p25_radio = false;
	nxdn_radio = false;
	m17_radio = false;
#if CONFIG_M17
	sim_m17_call[0] = '\0';
	sim_m17_fail = false;
	sim_m17_model = sim_m17_queue_fail = false;
	sim_m17_can_queued = 0;
	sim_m17_vfo_can = 0;
	sim_m17_vfo_squelch = false;
	sim_m17_queued = sim_m17_generation = sim_m17_requests = 0;
	sim_m17_override = sim_m17_vfo_dst[0] = sim_m17_vfo_dst[1] = 0;
	sim_kv_serial = 0;
	sim_m17_dst_n = 0;
#endif
	ysf_radio = false;
#if CONFIG_YSF
	sim_no_ysf_call = false;
#endif
	sim_tscc = false;
#if CONFIG_YSF
	memset(&sim_wx, 0, sizeof sim_wx);
	sim_wx.asked_cmd = YSF_WX_NONE;
	sim_wx_cmd = -1;
	sim_dgid = sim_rxdgid = sim_dgchan = -1;
	memset(&sim_ysf_vfo, 0, sizeof sim_ysf_vfo);
	sim_wx_arg = 0;
#endif
#if CONFIG_NXDN
	memset(&view.nxdn, 0, sizeof view.nxdn);
	view.nxdn.flags = RADIO_NXDN_9600;	// the NXDN settings' defaults (radio_nxdn.c): 9600 bit/s, RAN 1, group 1
	view.nxdn.tx_ran = 1;
	view.nxdn.talk = 1;
#endif
#if CONFIG_P25
	memset(&view.p25, 0, sizeof view.p25);
	view.p25.rx_nac = 0x293;	// the P25 settings' defaults (radio_p25.c): NAC 293, talk group 1
	view.p25.talk = 1;
#endif
	board.radio = NULL;
	ref_trim = false;
	knob_radio = false;
	vol_held = false;
	ui_svc_setting_set(UI_SET_KNOB_WHEN_LOCKED, 1);
	board.hwopts = NULL;
	board.hwopt_count = 0;
	hwopt_val[0] = HWOPT_NONE;
	hwopt_val[1] = 0;
	ui_svc_setting_set(UI_SET_VOLUME, RADIO_VOLUME_DEFAULT);
	ui_svc_setting_set(UI_SET_HINTS, 1);
	ui_svc_setting_set(UI_SET_LARGE_TEXT, 0);
	ui_svc_setting_set(UI_SET_BRIGHTNESS, 100);
	ui_svc_setting_set(UI_SET_SQUELCH, 5);
	ui_svc_setting_set(UI_SET_TOT_S, 180);
	ui_svc_setting_set(UI_SET_BACKLIGHT_S, 30);
	ui_svc_setting_set(UI_SET_REF_TRIM, 0);
	ui_svc_setting_set(UI_SET_POS_SOURCE, 0);
	ui_svc_setting_set(UI_SET_POS_FIXED_LAT, 0);
	ui_svc_setting_set(UI_SET_POS_FIXED_LON, 0);
	ui_svc_setting_set(UI_SET_POS_DMR_CALLS, 0);
	ui_svc_setting_set(UI_SET_POS_YSF_CALLS, 0);
	ui_svc_setting_set(UI_SET_LONG_PRESS_MS, 600);	// settings a flow changes start from their defaults
	ui_svc_setting_set(UI_SET_AUTO_LOCK_S, 0);
	ui_svc_setting_set(UI_SET_ARS_SERVER, 0);
	ui_svc_setting_set(UI_SET_IP_GATEWAY, 0);
	ui_svc_setting_set(UI_SET_PTT_LOCKED, 1);
	for (uint8_t id = UI_SET_CALL_END_TONE; id <= UI_SET_EMERGENCY_TONE; id++)
		ui_svc_setting_set(id, id != UI_SET_SCAN_TONE);	// as on a new radio: the scan stop tone off, the rest on
	ui_svc_setting_set(UI_SET_HEAR_ALL_DEFAULT, 0);
	ui_svc_setting_set(UI_SET_NOISE_REDUCTION, 1);
	ui_svc_setting_set(UI_SET_MIC_AGC, 0);
	ui_svc_setting_set(UI_SET_UPDOWN_HOME, 0);
	ui_svc_setting_set(UI_SET_VFO_STEP, 0);
	sim_step = 0;
	for (uint8_t k = UI_SET_KEY_FIRST; k <= UI_SET_KEY_LAST; k++)
		ui_svc_setting_set(k, 0);	// the side keys as the board has them
	ui_svc_setting_set(UI_SET_AUTO_OFF_MIN, 0);
	ui_svc_setting_set(UI_SET_BATTERY_SAVER, 0);
	ui_svc_setting_set(UI_SET_LOW_BATTERY, 15);
	ui_svc_setting_set(UI_SET_THEME, 0);
	ui_svc_setting_set(UI_SET_ACCENT, 0);
	ui_svc_setting_set(UI_SET_STRIP, 1);
	ui_svc_setting_set(UI_SET_ALIAS_SHOW, 1);
	ui_svc_setting_set(UI_SET_MESSAGE_TONE, 1);
	ui_svc_setting_set(UI_SET_MSG_FORMAT, 255);
	ui_svc_setting_set(UI_SET_VIBRATE, 1);
	ui_svc_setting_set(UI_SET_PRIVACY_TYPE, 0);
	ui_svc_setting_set(UI_SET_PRIVACY_KEY, 0);
	ui_svc_setting_set(UI_SET_ROAM_SURVEY, 1);
	ui_svc_setting_set(UI_SET_ROAM_BEACON_S, 60);
	ui_svc_setting_set(UI_SET_ROAM_BEACON_LEN, 4);
	ui_svc_setting_set(UI_SET_ROAM_PROBE, 0);
	ui_svc_setting_set(UI_SET_CRASH_MODE, UI_CRASH_SEND_OFF);
	ui_svc_setting_set(UI_SET_CRASH_CONTACT, 0);
	// English, or the language UI_LANG names ("es": a gallery in that language, docs/dev/translating.md)
	const char *lang = getenv("UI_LANG");
	ui_svc_setting_set(UI_SET_LANGUAGE, lang != NULL && strlen(lang) == 2 ? (uint8_t)lang[0] << 8 | (uint8_t)lang[1] : 0);
#if CONFIG_DUAL_WATCH
	ui_svc_setting_set(UI_SET_DUAL_TALK_BACK, 0);
	ui_svc_setting_set(UI_SET_DUAL_B, 0);
	memset(sim_dual, 0, sizeof sim_dual);
	sim_at = 0xFF;
	hop_next = -1;
	sim_keep_ok[0] = sim_keep_ok[1] = false;
#endif
	memset(&crash_sim, 0, sizeof crash_sim);
	memset(&zs_sim, 0, sizeof zs_sim);
	ptt_blocked = false;
	ui_app_init(&view);
	presses = 0;
	advance(200);
}

static const struct { const char *name; uint8_t action; } keys[] = {
	{ "up", ACT_NAV_UP }, { "down", ACT_NAV_DOWN }, { "left", ACT_NAV_LEFT }, { "right", ACT_NAV_RIGHT },
	{ "ok", ACT_SELECT }, { "back", ACT_BACK }, { "quick", ACT_QUICK }, { "ctx", ACT_CONTEXT },
	{ "tt", ACT_TALK_TARGET }, { "mon", ACT_MONITOR }, { "emerg", ACT_EMERGENCY }, { "user1", ACT_USER_1 },
	{ "user2", ACT_USER_2 }, { "user3", ACT_USER_3 }, { "user4", ACT_USER_4 },
	// what a reassigned side key sends (core/input/keyassign.h)
	{ "powerkey", ACT_POWER }, { "zone+", ACT_ZONE_UP }, { "zone-", ACT_ZONE_DOWN }, { "scankey", ACT_SCAN },
	{ "lockkey", ACT_LOCK }, { "cbkey", ACT_CALL_BACK },
	{ "homekey", ACT_HOME_ZONE }, { "copykey", ACT_COPY_VFO },
	{ "dualkey", ACT_DUAL_WATCH }, { "abkey", ACT_AB },	// dual watch's side key functions
	{ "vfokey", ACT_VFO_TOGGLE },		// a VFO/MR key in the board's key map, or a side key set to VFO/Channel
	{ "labelkey", ACT_TALK_LABEL },
	{ "skipkey", ACT_SCAN_SKIP },
	{ "monkey", ACT_MONITOR_TOGGLE },
	{ "splitkey", ACT_SPLIT },
	{ "volkey", ACT_VOLUME },
	{ "roomskey", ACT_YSF_ROOMS },
	{ "0", ACT_DIGIT_0 }, { "1", ACT_DIGIT_1 }, { "2", ACT_DIGIT_2 }, { "3", ACT_DIGIT_3 }, { "4", ACT_DIGIT_4 },
	{ "5", ACT_DIGIT_5 }, { "6", ACT_DIGIT_6 }, { "7", ACT_DIGIT_7 }, { "8", ACT_DIGIT_8 }, { "9", ACT_DIGIT_9 },
};

static bool on_map(uint8_t action, bool lng)
{
	if ((action >= ACT_POWER && action <= ACT_VOLUME) || action == ACT_VFO_TOGGLE || action == ACT_DUAL_WATCH ||
	    action == ACT_AB || action == ACT_TALK_TARGET || action == ACT_TALK_LABEL ||
	    action == ACT_SCAN_SKIP || action == ACT_MONITOR_TOGGLE || action == ACT_SPLIT || action == ACT_YSF_ROOMS)
		// any side key can be set to send these; the few-key map has none, but a radio with side keys and no QUICK key
		// is the case the key lock needs on it
		return board.side_key_count != 0 || cur_map == SIM_MAP_F;

	for (int i = 0; i < board.keymap_len; i++) {
		const keymap_entry_t *k = &board.keymap[i];
		if ((!lng && k->short_action == action) || (lng && k->long_action == action))
			return true;
	}
	return false;
}

static bool press(const char *name, bool lng, char *err, size_t len)
{
	if (strcmp(name, "enc+") == 0 || strcmp(name, "enc-") == 0) {
		if (!(board.caps & CAP_ENCODER)) {
			snprintf(err, len, "no encoder on this key map");
			return false;
		}
		input_event_t ev = { ACT_ENC_STEP, GESTURE_DOWN, (int8_t)(name[3] == '+' ? 1 : -1) };
		presses++;
		ui_app_key(&ev);
		advance(PRESS_MS);
		return true;
	}
	// "sk2": the key itself, whatever the key map gives it (keys[] are actions, which any side key can send)
	if (strcmp(name, "sk2") == 0) {
		for (int i = 0; i < board.keymap_len; i++) {
			const keymap_entry_t *k = &board.keymap[i];
			if (k->bit != K_SK2)
				continue;
			input_event_t ev = { lng ? k->long_action : k->short_action,
					     (uint8_t)(lng ? GESTURE_LONG : GESTURE_PRESS), 0 };
			presses++;
			advance(lng ? LONG_MS : PRESS_MS / 2);
			ui_app_key(&ev);
			advance(PRESS_MS / 2);
			return true;
		}
		snprintf(err, len, "no SK2 on this key map");
		return false;
	}
	for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
		if (strcmp(name, keys[i].name) != 0)
			continue;
		uint8_t a = keys[i].action;
		if (!on_map(a, lng) && !(a == ACT_MONITOR && on_map(a, false))) {
			snprintf(err, len, "no key for %s%s on this key map", lng ? "long " : "", name);
			return false;
		}
		presses++;
		if (a == ACT_MONITOR) {
			// The radio gets the edge first, as on the radio (input_forward runs before the UI's queue, and the
			// radio task outranks the UI): the UI reads the view the edge already changed
			input_event_t ev = { ACT_MONITOR, GESTURE_DOWN, 0 };
			radio_req_monitor(true);
			ui_app_key(&ev);
			advance(lng ? LONG_MS : PRESS_MS);
			ev.gesture = GESTURE_UP;
			radio_req_monitor(false);
			ui_app_key(&ev);
			return true;
		}
		input_event_t ev = { a, (uint8_t)(lng ? GESTURE_LONG : GESTURE_PRESS), 0 };
		advance(lng ? LONG_MS : PRESS_MS / 2);
		if (hop_next >= 0) {	// the radio moved while the UI task waited: the view it reads first (ui.c)
			sim_tune(hop_next);
			hop_next = -1;
		}
		ui_app_key(&ev);
		advance(PRESS_MS / 2);
		return true;
	}
	snprintf(err, len, "unknown key %s", name);
	return false;
}

static const char *screen(void)
{
	ui_app_status_t s;
	ui_app_status(&s);
	return s.screen;
}

static bool check(const char *kv, char *err, size_t len)
{
	char key[32], want[64], got[64];
	const char *eq = strchr(kv, '=');
	if (eq == NULL || eq - kv >= (long)sizeof key) {
		snprintf(err, len, "bad expect %s", kv);
		return false;
	}
	memcpy(key, kv, (size_t)(eq - kv));
	key[eq - kv] = 0;
	snprintf(want, sizeof want, "%s", eq + 1);
	for (char *p = want; *p; p++)
		if (*p == '_' && strcmp(key, "showsraw") != 0 && strcmp(key, "hidesraw") != 0)
			*p = ' ';
	ui_app_status_t s;
	ui_app_status(&s);
	bool prefix = false;
	if (strcmp(key, "screen") == 0) snprintf(got, sizeof got, "%s", s.screen);
	else if (strcmp(key, "focus") == 0) { snprintf(got, sizeof got, "%s", ui_app_focus_label()); prefix = true; }
#if CONFIG_M17
	else if (strcmp(key, "focusvalue") == 0) {
		const ui_scr_def_t *def = ui_scr[ui_frame()->scr];
		ui_item_t it = { 0 };
		if (def->item != NULL && s.focus < s.count)
			def->item(s.focus, &it);
		snprintf(got, sizeof got, "%s", it.value);
	}
	else if (strcmp(key, "ctslot") == 0)	// the slot of the last contact written
		snprintf(got, sizeof got, "%u", n_ct_edits > 0 ? (unsigned)sim_ct_edits[n_ct_edits - 1u].index : 0u);
	else if (strcmp(key, "marked") == 0) {	// the labels of the rows that carry the in-force dot as their key, comma apart
		const ui_scr_def_t *def = ui_scr[ui_frame()->scr];
		got[0] = '\0';
		for (uint16_t i = 0; def->item != NULL && i < s.count; i++) {
			ui_item_t it = { 0 };
			def->item(i, &it);
			if (it.num != GLYPH_DOT[0])
				continue;
			if (got[0] != '\0')
				strncat(got, ",", sizeof got - strlen(got) - 1);
			strncat(got, it.label, sizeof got - strlen(got) - 1);
		}
		if (got[0] == '\0')
			snprintf(got, sizeof got, "none");
	}
	else if (strcmp(key, "quick8") == 0) {
		char label[24];
		if (!ui_quick_tile(7, ui_view(), &ui_st, label, sizeof label, got, sizeof got))
			got[0] = '\0';
	}
	else if (strcmp(key, "m17can") == 0) snprintf(got, sizeof got, "%u", view.m17.can);
	else if (strcmp(key, "m17squelch") == 0) snprintf(got, sizeof got, "%u", view.m17_selected.can_squelch);
	else if (strcmp(key, "m17tx") == 0) snprintf(got, sizeof got, "%s", view.m17.tx_dst);
	else if (strcmp(key, "m17base") == 0) sim_m17_text(view.m17_selected.base_dst, got, sizeof got);
	else if (strcmp(key, "m17selected") == 0) sim_m17_text(view.m17_selected.effective_dst, got, sizeof got);
	else if (strcmp(key, "m17programmed") == 0) {
		const ui_air_conv_t *air = sim_air(view.channel_number);
		sim_m17_text(air != NULL ? air->m17.dst : 0, got, sizeof got);
	}
	else if (strcmp(key, "m17gen") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.m17_selected.generation);
	else if (strcmp(key, "m17requests") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_m17_requests);
#endif
	else if (strcmp(key, "zone") == 0) snprintf(got, sizeof got, "%u", view.zone_index);
	else if (strcmp(key, "pos") == 0) snprintf(got, sizeof got, "%u", view.zone_pos + 1u);
	else if (strcmp(key, "vfo") == 0) snprintf(got, sizeof got, "%u", view.vfo);
	else if (strcmp(key, "freq") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.ch.rx_hz);
	else if (strcmp(key, "txfreq") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.ch.tx_hz);
#if CONFIG_SATELLITE_TLE
	else if (strcmp(key, "sattracking") == 0) snprintf(got, sizeof got, "%u", satellite_view.tracking.tracking);
#endif
	else if (strcmp(key, "mode") == 0) snprintf(got, sizeof got, "%s", view.ch.mode == RADIO_MODE_DMR ? "dmr" :
								     view.ch.mode == RADIO_MODE_P25 ? "p25" :
								     view.ch.mode == RADIO_MODE_NXDN ? "nxdn" :
								     view.ch.mode == RADIO_MODE_YSF ? "ysf" : view.ch.mode == RADIO_MODE_M17 ? "m17" : "fm");
	else if (strcmp(key, "tx") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.tx_count);
	else if (strncmp(key, "chsq", 4) == 0) {	// chsq41: stored channel 41's own squelch level
		channel_t c;
		snprintf(got, sizeof got, "%d", codeplug_channel((uint16_t)atoi(key + 4), &c) ? c.squelch : -1);
	}
#if CONFIG_YSF
	else if (strcmp(key, "wxcmd") == 0) snprintf(got, sizeof got, "%d", sim_wx_cmd);
	else if (strcmp(key, "dgid") == 0) snprintf(got, sizeof got, "%d", sim_dgid);
	else if (strcmp(key, "rxdgid") == 0) snprintf(got, sizeof got, "%d", sim_rxdgid);
	else if (strcmp(key, "dgchan") == 0) snprintf(got, sizeof got, "%d", sim_dgchan);
	else if (strcmp(key, "wxarg") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_wx_arg);
#endif
	else if (strcmp(key, "txid") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.tx_id);
	else if (strcmp(key, "txpriv") == 0) snprintf(got, sizeof got, "%u", sim_rec.tx_private);
	else if (strcmp(key, "talk") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.dmr.target_id);
	else if (strcmp(key, "vol") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_VOLUME));
	else if (strcmp(key, "locked") == 0) snprintf(got, sizeof got, "%u", s.locked);
	else if (strcmp(key, "gps") == 0) snprintf(got, sizeof got, "%u", s.gps);	// UI_GPS_*: the strip's icon
	else if (strcmp(key, "volhold") == 0) snprintf(got, sizeof got, "%u", vol_held);
	else if (strcmp(key, "query") == 0) snprintf(got, sizeof got, "%s", s.query);
	else if (strcmp(key, "banner") == 0) { snprintf(got, sizeof got, "%s", s.banner[0] ? s.banner : "none"); prefix = true; }
	else if (strcmp(key, "toast") == 0) { snprintf(got, sizeof got, "%s", s.toast[0] ? s.toast : "none"); prefix = true; }
	else if (strcmp(key, "power") == 0) snprintf(got, sizeof got, "%u", view.power);
	else if (strcmp(key, "sq") == 0) snprintf(got, sizeof got, "%u", view.squelch);
	// A tone as the debug link writes it, type:value ("ctcss:1000", "none:0")
	else if (strcmp(key, "txtone") == 0 || strcmp(key, "rxtone") == 0) {
		static const char *const kinds[] = { "none", "ctcss", "dcs", "dcs_inv" };
		const subtone_t *t = key[0] == 't' ? &view.ch.tx_tone : &view.ch.rx_tone;
		snprintf(got, sizeof got, "%s:%u", kinds[t->type & 3u], t->type == TONE_NONE ? 0u : (unsigned)t->value);
	}
	else if (strcmp(key, "ts") == 0) snprintf(got, sizeof got, "%u", view.dmr.ts);
	else if (strcmp(key, "cc") == 0) snprintf(got, sizeof got, "%u", view.dmr.cc);
	else if (strcmp(key, "temporary") == 0) snprintf(got, sizeof got, "%u", view.temporary);
	else if (strcmp(key, "writes") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.codeplug_writes);
	else if (strcmp(key, "checks") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.radio_checks);
	else if (strcmp(key, "alerts") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.call_alerts);
	else if (strcmp(key, "sent") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.messages_sent);
	else if (strcmp(key, "text") == 0) snprintf(got, sizeof got, "%s", sim_rec.last_text);
	else if (strcmp(key, "aprs_to") == 0) snprintf(got, sizeof got, "%s", sim_rec.last_aprs_to);
	else if (strcmp(key, "aprs_flags") == 0) snprintf(got, sizeof got, "%u", sim_rec.last_aprs_flags);
	else if (strcmp(key, "scanning") == 0) snprintf(got, sizeof got, "%u", view.scan != 0 && view.scan != 3);
#if CONFIG_DUAL_WATCH
	else if (strcmp(key, "dual") == 0) snprintf(got, sizeof got, "%u", ui_st.dual.on && view.scan == 3);
	else if (strcmp(key, "azone") == 0) snprintf(got, sizeof got, "%u", sim_dual[0].zone);
	else if (strcmp(key, "apos") == 0) snprintf(got, sizeof got, "%u", sim_dual[0].pos + 1u);
	else if (strcmp(key, "bzone") == 0) snprintf(got, sizeof got, "%u", sim_dual[1].zone);
	else if (strcmp(key, "bvfo") == 0) snprintf(got, sizeof got, "%u", sim_dual[1].vfo);
	else if (strcmp(key, "savepos") == 0) snprintf(got, sizeof got, "%u", save_view != NULL ? save_view->zone_pos + 1u : 0u);
	else if (strcmp(key, "bpos") == 0) snprintf(got, sizeof got, "%u", sim_dual[1].pos + 1u);
	else if (strcmp(key, "avfo") == 0) snprintf(got, sizeof got, "%u", sim_dual[0].vfo);
	else if (strcmp(key, "bfreq") == 0) snprintf(got, sizeof got, "%u", (unsigned)ui_st.dual.pane[1].rx_hz);
	// What the UI works from (ui_view): in dual watch, the selected channel wherever the receiver is
	else if (strcmp(key, "uipos") == 0) snprintf(got, sizeof got, "%u", ui_view()->zone_pos + 1u);
	else if (strcmp(key, "uitemp") == 0) snprintf(got, sizeof got, "%u", ui_view()->temporary);
	else if (strcmp(key, "entry") == 0) snprintf(got, sizeof got, "%s", ui_st.entry ? ui_st.entry_digits : "none");
	else if (strcmp(key, "sel") == 0) snprintf(got, sizeof got, "%c", ui_st.dual.sel ? 'B' : 'A');
	else if (strcmp(key, "rx") == 0) snprintf(got, sizeof got, "%c", "AB-"[ui_st.dual.rx > 1 ? 2 : ui_st.dual.rx]);
	else if (strcmp(key, "last") == 0) snprintf(got, sizeof got, "%c", "AB-"[ui_st.dual.last > 1 ? 2 : ui_st.dual.last]);
	else if (strcmp(key, "calls") == 0) snprintf(got, sizeof got, "%u", ui_st.dual.calls);
#endif
	else if (strcmp(key, "privacy") == 0) snprintf(got, sizeof got, "%u", view.dmr.privacy);
	else if (strcmp(key, "hearall") == 0) snprintf(got, sizeof got, "%u", view.dmr.hear_all_latch);
	else if (strcmp(key, "vox") == 0) snprintf(got, sizeof got, "%u", view.vox_on);
#if CONFIG_BENCH_DIAG && CONFIG_P25
	else if (strcmp(key, "pattern") == 0) snprintf(got, sizeof got, "%u", p25_pattern);
#endif
	else if (strcmp(key, "focusid") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.dmr.focus_id);
#if CONFIG_DMR_TRUNK
	else if (strcmp(key, "dial") == 0) snprintf(got, sizeof got, "%s", t3_dial_digits);
#endif
	else if (strcmp(key, "longpress") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.long_press_ms);
	else if (strcmp(key, "monitor") == 0) snprintf(got, sizeof got, "%u", view.monitor);
	else if (strcmp(key, "split") == 0) snprintf(got, sizeof got, "%u", view.split);	// RADIO_SPLIT_*
	else if (strcmp(key, "txhz") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.ch.tx_hz);
	else if (strcmp(key, "beeps") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.beeps);
	else if (strcmp(key, "beep") == 0) snprintf(got, sizeof got, "%u", sim_rec.last_beep);	// ui_beep_t
	else if (strcmp(key, "vibes") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.vibes);
	else if (strcmp(key, "vibe") == 0) snprintf(got, sizeof got, "%u", sim_rec.last_vibe);	// ui_vibe_t
	else if (strcmp(key, "shows") == 0 || strcmp(key, "showsraw") == 0 || strcmp(key, "draws") == 0) {
		got[0] = 0;
		for (int i = 0; i < live_n; i++) {
			if (strcmp(key, "draws") == 0 ? strcmp(live[i].s, want) == 0 : strstr(live[i].s, want) != NULL) {
				snprintf(got, sizeof got, "%s", want);
				break;
			}
			if (strlen(got) + strlen(live[i].s) + 3 < sizeof got) {	// else what is there, for the message
				strcat(got, "|");
				strcat(got, live[i].s);
			}
		}
	}
	else if (strcmp(key, "markafter") == 0 || strcmp(key, "nomarkafter") == 0) {
		// A mark drawn (not a text) within a character cell right of the text that contains the value (an icon
		// beside a word), or none
		bool mark = false;
		for (int i = 0; i < live_n; i++) {
			if (strstr(live[i].s, want) == NULL || live[i].s[0] == 0)
				continue;
			int cw = (live[i].x1 - live[i].x0) / (int)strlen(live[i].s);
			color_t paper = gfx_get_pixel(live[i].x0, live[i].y0);
			for (int py = live[i].y0; py < live[i].y1; py++)
				for (int px = live[i].x1; px < live[i].x1 + cw && px < gfx_width(); px++)
					mark |= gfx_get_pixel(px, py) != paper;
		}
		snprintf(got, sizeof got, "%s", mark == (key[0] == 'm') ? want : mark ? "a mark after it" : "nothing after it");
	}
	else if (strcmp(key, "centered") == 0) {	// a text that contains the value, its middle within a cell of the screen's
		snprintf(got, sizeof got, "not shown");
		for (int i = 0; i < live_n; i++) {
			if (strstr(live[i].s, want) == NULL || live[i].s[0] == 0)
				continue;
			int cw = (live[i].x1 - live[i].x0) / (int)strlen(live[i].s);
			int off = (live[i].x0 + live[i].x1) / 2 - gfx_width() / 2;
			if (off >= -cw && off <= cw) {
				snprintf(got, sizeof got, "%s", want);
				break;
			}
			snprintf(got, sizeof got, "%d px off center", off);
		}
	}
	else if (strcmp(key, "inside") == 0) {	// a text that contains the value is shown, none of them off the screen
		snprintf(got, sizeof got, "not shown");
		for (int i = 0; i < live_n; i++)
			if (strstr(live[i].s, want) != NULL)
				snprintf(got, sizeof got, "%s", want);
		for (int i = 0; i < issue_n; i++)
			if (strncmp(issues[i], "outside the screen", 18) == 0 && strstr(issues[i], want) != NULL)
				snprintf(got, sizeof got, "%.*s", (int)sizeof got - 1, issues[i]);
	}
	else if (strcmp(key, "hides") == 0 || strcmp(key, "hidesraw") == 0) {	// no text on the screen contains the value
		snprintf(got, sizeof got, "%s", want);
		for (int i = 0; i < live_n; i++)
			if (strstr(live[i].s, want) != NULL)
				snprintf(got, sizeof got, "shown in \"%s\"", live[i].s);
	}
	else if (strcmp(key, "volbar_at") == 0) snprintf(got, sizeof got, "%s", s.volbar_top ? "top" : "bottom");
	else if (strcmp(key, "volbar") == 0) snprintf(got, sizeof got, "%d", s.volbar);	// the knob's bar, -1 = none
	else if (strcmp(key, "volbar_b") == 0) snprintf(got, sizeof got, "%d", s.volbar_b);	// side B's, stacked; -1 = one bar
	else if (strcmp(key, "volbar_side") == 0) snprintf(got, sizeof got, "%s", s.volbar_side ? "b" : "a");	// the side marked
	else if (strcmp(key, "pttblock") == 0) snprintf(got, sizeof got, "%u", ptt_blocked);
	else if (strcmp(key, "poweroff") == 0) snprintf(got, sizeof got, "%u", ui_app_power_off_due());
	else if (strcmp(key, "wake") == 0) snprintf(got, sizeof got, "%u", ui_app_take_wake());	// the backlight asked for
	else if (strncmp(key, "set", 3) == 0 && key[3] >= '0' && key[3] <= '9')	// set<N>: ui_setting_t N's value
		snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get((uint8_t)atoi(key + 3)));
	else if (strcmp(key, "radio_tot") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.tot_s);
	else if (strcmp(key, "radio_backlight") == 0) snprintf(got, sizeof got, "%ld", (long)sim_rec.backlight_s);
#if CONFIG_M17 && CONFIG_M17_PACKET
	else if (strcmp(key, "m17count") == 0) snprintf(got, sizeof got, "%u", n_m17_inbox);
	else if (strcmp(key, "m17unread") == 0) {
		ui_m17_msg_summary_t summary;
		ui_svc_m17_msg_summary(&summary);
		snprintf(got, sizeof got, "%u", summary.unread);
	}
	else if (strcmp(key, "m17q") == 0) snprintf(got, sizeof got, "%u", sim_rec.m17_pending);
	else if (strcmp(key, "m17queued") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.m17_queued);
	else if (strcmp(key, "m17done") == 0) snprintf(got, sizeof got, "%u", (unsigned)sim_rec.m17_done);
	else if (strcmp(key, "m17dest") == 0) snprintf(got, sizeof got, "%s", sim_rec.m17_dest);
	else if (strcmp(key, "m17body") == 0) snprintf(got, sizeof got, "%s", sim_rec.m17_body);
	else if (strcmp(key, "m17via") == 0) snprintf(got, sizeof got, "%s", sim_rec.m17_via);
#endif
	else if (strcmp(key, "count") == 0) snprintf(got, sizeof got, "%u", s.count);
	else if (strcmp(key, "depth") == 0) snprintf(got, sizeof got, "%u", s.depth);
	else if (strcmp(key, "hotspot") == 0) snprintf(got, sizeof got, "%u", hotspot_on);
	else if (strcmp(key, "usbnet") == 0) snprintf(got, sizeof got, "%u", usb_net);
	else if (strcmp(key, "aprs_sent") == 0) snprintf(got, sizeof got, "%u", (unsigned)aprs_sim.sent);
	else if (strcmp(key, "zs_sends") == 0) snprintf(got, sizeof got, "%u", zs_sim.sends);
	else if (strcmp(key, "zs_one") == 0) snprintf(got, sizeof got, "%u", zs_sim.sent_one);
	else if (strcmp(key, "zs_zone") == 0) snprintf(got, sizeof got, "%u", zs_sim.sent_zone);
	else if (strcmp(key, "zs_pos") == 0) snprintf(got, sizeof got, "%u", zs_sim.sent_pos);
	else if (strcmp(key, "crash_sends") == 0) snprintf(got, sizeof got, "%u", crash_sim.sends);
	else if (strcmp(key, "crash_seen") == 0) snprintf(got, sizeof got, "%u", crash_sim.seen);
	else if (strcmp(key, "crash_have") == 0) snprintf(got, sizeof got, "%u", crash_sim.have);
	else if (strcmp(key, "aprs_auto") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.tx_on);
	else if (strcmp(key, "aprs_region") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.region);
	else if (strcmp(key, "aprs_freq") == 0) snprintf(got, sizeof got, "%u", (unsigned)aprs_sim.cfg.freq_hz);
	else if (strcmp(key, "aprs_interval") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.interval_s);
	else if (strcmp(key, "aprs_smart") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.smart);
	else if (strcmp(key, "aprs_via") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.via);
	else if (strcmp(key, "pos_source") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_SOURCE));
	else if (strcmp(key, "aprs_power") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.power);
	else if (strcmp(key, "aprs_path") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.path);
	else if (strcmp(key, "aprs_ssid") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.ssid);
	else if (strcmp(key, "pos_alt") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_FIXED_ALT));
	else if (strcmp(key, "pos_lat") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_FIXED_LAT));
	else if (strcmp(key, "pos_lon") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_FIXED_LON));
	else if (strcmp(key, "pos_ysfgps") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_YSF_CALLS));
	else if (strcmp(key, "pos_dmrgps") == 0) snprintf(got, sizeof got, "%d", (int)ui_svc_setting_get(UI_SET_POS_DMR_CALLS));
	else if (strcmp(key, "aprs_kiss") == 0) snprintf(got, sizeof got, "%u", aprs_sim.cfg.kiss);
#if CONFIG_DMR_ROAMING
	else if (strcmp(key, "roam") == 0) snprintf(got, sizeof got, "%u", view.roam.state);	// RROAM_STATE_*
	else if (strcmp(key, "roamzone") == 0) snprintf(got, sizeof got, "%u", view.roam.zone_on);
	else if (strcmp(key, "roams") == 0) snprintf(got, sizeof got, "%u", (unsigned)view.roam.roams);
#endif
	else {
		snprintf(err, len, "unknown expect key %s", key);
		return false;
	}
	bool ok = strcmp(want, "*") == 0 || (prefix ? strncmp(got, want, strlen(want)) == 0 : strcmp(got, want) == 0);
	if (!ok)
		snprintf(err, len, "expected %s=%s, got %s (screen %s)", key, want, got, s.screen);
	return ok;
}

static bool run_token(char *t, char *err, size_t len)
{
	char *arg = strchr(t, ':');
	if (arg != NULL)
		*arg++ = 0;
	if (strcmp(t, "long") == 0)
		return press(arg, true, err, len);
	if (strcmp(t, "ptt") == 0) {
		uint32_t ms = arg != NULL ? (uint32_t)atoi(arg) : 1000u;
		if (!on_map(ACT_PTT, false)) {
			snprintf(err, len, "no PTT");
			return false;
		}
		presses++;
		input_event_t ev = { ACT_PTT, GESTURE_DOWN, 0 };
		ui_app_key(&ev);
		if (!ptt_blocked)
			ptt(true);
		ptt_up_at = now_ms + ms;
		advance(ms + TICK_MS);
		return true;
	}
	if (strcmp(t, "pttdown") == 0) {	// PTT held until pttup (for a look at the TX screen)
		presses++;
		input_event_t ev = { ACT_PTT, GESTURE_DOWN, 0 };
		ui_app_key(&ev);
		if (!ptt_blocked)
			ptt(true);
		advance(1500);
		return true;
	}
	if (strcmp(t, "datatx") == 0 || strcmp(t, "dataend") == 0) {	// the DMR stack sends a data burst list without PTT
		bool on = t[4] == 't';
		view.state = on ? RS_TX : RS_IDLE;
		view.dmr.state = on ? RDMR_TX_DATA : RDMR_IDLE;
		view.tx_elapsed_ms = 0;
		changed();
		advance(1500);
		return true;
	}
	if (strcmp(t, "aprstx") == 0 || strcmp(t, "aprsend") == 0) {
		bool on = strcmp(t, "aprstx") == 0;
		view.state = on ? RS_TX : RS_IDLE;
		view.aprs_tx = on;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "dtmf") == 0 && arg != NULL) {
		const char *d = arg;
		size_t n = strlen(d);
		if (n > RADIO_DTMF_SHOWN)
			d += n - RADIO_DTMF_SHOWN;	// the newest, as the radio core keeps them
		snprintf(view.dtmf_digits, sizeof view.dtmf_digits, "%s", d);
		view.dtmf_sent = (uint16_t)(view.dtmf_sent + n);
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "pttup") == 0) {
		input_event_t ev = { ACT_PTT, GESTURE_UP, 0 };
		ui_app_key(&ev);
		ptt(false);
		advance(200);
		return true;
	}
	if (strcmp(t, "unlocked") == 0 && arg != NULL) {	// the synthesizer can't lock on the frequency
		view.rx_unlocked = strcmp(arg, "on") == 0;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "tscc") == 0) {	// a trunked site's control channel on the frequency
		sim_tscc = true;
		return true;
	}
	if (strcmp(t, "offband") == 0 && arg != NULL) {	// a channel outside the radio's bands
		view.rx_off_band = strcmp(arg, "on") == 0;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "timeout") == 0) {	// the TX timeout cuts the transmission off while PTT is still held
		if (view.state == RS_TX) {
			view.state = RS_TX_DENIED;
			view.tx_deny = TXDENY_TIMEOUT;
			view.dmr.state = RDMR_IDLE;
			changed();
		}
		advance(200);
		return true;
	}
	if (strcmp(t, "autolock") == 0 && arg != NULL) {	// Settings > Keys > Auto lock
		int32_t sec = atoi(arg);
		ui_svc_setting_set(UI_SET_AUTO_LOCK_S, sec);
		ui_apply_setting(UI_SET_AUTO_LOCK_S, sec);
		advance(200);
		return true;
	}
	if (strcmp(t, "hints") == 0 && arg != NULL) {	// Settings > Display > Hint row
		bool on = strcmp(arg, "on") == 0;
		if (!on && strcmp(arg, "off") != 0) {
			snprintf(err, len, "hints: expected on or off, got %s", arg);
			return false;
		}
		ui_svc_setting_set(UI_SET_HINTS, on);
		ui_apply_setting(UI_SET_HINTS, on);
		advance(200);
		return true;
	}
	if (strcmp(t, "pttlocked") == 0 && arg != NULL) {	// Settings > Key lock > PTT when locked
		bool on = strcmp(arg, "on") == 0;
		if (!on && strcmp(arg, "off") != 0) {
			snprintf(err, len, "pttlocked: expected on or off, got %s", arg);
			return false;
		}
		ui_svc_setting_set(UI_SET_PTT_LOCKED, on);
		ui_apply_setting(UI_SET_PTT_LOCKED, on);
		advance(200);
		return true;
	}
	if (strcmp(t, "autotx") == 0) {		// the radio keys by itself (an APRS beacon): TX without a PTT event
		ptt(true);
		advance(500);
		return true;
	}
	if (strcmp(t, "autotxend") == 0) {
		ptt(false);
		advance(200);
		return true;
	}
	if (strcmp(t, "mondown") == 0 || strcmp(t, "monup") == 0) {	// the monitor key held, as `mon` sends it
		bool down = t[3] == 'd';
		if (down)
			presses++;
		input_event_t ev = { ACT_MONITOR, down ? GESTURE_DOWN : GESTURE_UP, 0 };
		radio_req_monitor(down);	// the radio first, as on the radio (see `mon`)
		ui_app_key(&ev);
		advance(200);
		return true;
	}
	if (strcmp(t, "wait") == 0) {
		advance(arg != NULL ? (uint32_t)atoi(arg) : 1000u);
		return true;
	}
	if (strcmp(t, "rx") == 0 || strcmp(t, "call") == 0) {
		unsigned src = 0, dst = 0;
		char kind = 'g', alias[32] = "";
		if (arg == NULL || sscanf(arg, "%u,%u,%c,%31[^\n]", &src, &dst, &kind, alias) < 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		for (char *p = alias; *p; p++)
			if (*p == '_')
				*p = ' ';
		rx_start(src, dst, kind != 'p', alias);
		if (t[0] == 'c') {
			advance(2000);
			rx_end();
			advance(1000);
		} else {
			advance(300);
		}
		return true;
	}
	if (strcmp(t, "receivers") == 0 && arg != NULL) {
		sim_receivers = (uint8_t)atoi(arg);
		return true;
	}
	if ((strcmp(t, "rxa") == 0 || strcmp(t, "rxb") == 0) && arg != NULL) {
		unsigned src = 0, dst = 0;
		char kind = 'g';
		if (sscanf(arg, "%u,%u,%c", &src, &dst, &kind) < 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		ui_dual_rx_t *x = &sim_drx[t[2] == 'b'];
		memset(x, 0, sizeof *x);
		x->active = x->dmr = true;
		x->heard = !sim_drx[t[2] != 'b'].active;
		x->group = kind != 'p';
		x->src = src;
		x->dst = dst;
		x->rssi_dbm = t[2] == 'b' ? -92 : -71;
		strncpy(x->src_name, contact_name(src, false), sizeof x->src_name - 1);
		changed();
		advance(300);
		return true;
	}
	if (strcmp(t, "rxaend") == 0 || strcmp(t, "rxbend") == 0) {
		ui_dual_rx_t *x = &sim_drx[t[2] == 'b'], *o = &sim_drx[t[2] != 'b'];
		x->active = x->heard = false;
		o->heard = o->active;	// the other call's audio now
		changed();
		advance(300);
		return true;
	}
	if (strcmp(t, "chbad") == 0 && arg != NULL) {
		sim_ch_bad = (uint16_t)atoi(arg);
		return true;
	}
	if (strcmp(t, "cpwrite") == 0 || (strcmp(t, "cpdel") == 0 && arg != NULL) ||
			(strcmp(t, "zonesize") == 0 && arg != NULL)) {	// the codeplug changes under the radio
		if (t[2] == 'w') {
			sim_cp_insert = true;
		} else if (t[2] == 'd') {
			sim_cp_deleted = (uint16_t)atoi(arg);
		} else {
			unsigned zi = 0, n = 0;
			if (sscanf(arg, "%u,%u", &zi, &n) == 2 && zi < 3)
				sim_zone_size[zi] = (uint8_t)n;
		}
		sim_cp_serial++;
		if (view.scan != 3 && !view.vfo)
			load_channel();
		advance(300);
		return true;
	}
#if CONFIG_ZONE_EDIT
	if (strcmp(t, "zonejob") == 0 && arg != NULL) {	// not the UI's own edit: its screens learn of it from the log
		zone_op_t op;
		memset(&op, 0, sizeof op);
		op.kind = ZONE_OP_DELETE;
		op.zone = (uint16_t)atoi(arg);
		ui_svc_zone_edit(&op);
		advance(300);
		return true;
	}
#endif
#if CONFIG_DMR_TRUNK
	if (strcmp(t, "t3") == 0) {		// channels 3 and 5 become trunked (see t3_view)
		t3_tagged = true;
		t3_view();
		serial++;
		return true;
	}
	if (strcmp(t, "t3ring") == 0 && arg != NULL) {
		view.t3.ring_src = (uint32_t)atoi(arg);
		serial++;
		advance(100);
		return true;
	}
	if (strcmp(t, "t3cli") == 0) {		// the next call from the PSTN gateway gives this caller's number
		snprintf(t3_cli_digits, sizeof t3_cli_digits, "%s", arg != NULL ? arg : "");
		return true;
	}
	// hunt, other (hunting, another system heard), otherkind (one of another kind: FID 0x06), denyother /
	// denyotherkind (PTT refused for either), regrefused,
	// denyreg (PTT refused for it), denyunmapped (PTT: the grant named channel 311, which no row lists), follow,
	// refused, fallback, back, requesting (PTT held, no answer yet), grantwait (the same, not keyed), failbusy /
	// failnoanswer (a call failed after PTT was let go: the line busy, rang unanswered)
	if (strcmp(t, "t3state") == 0 && arg != NULL && view.t3.sys != 0) {
		view.t3.on = true;
		view.t3.fallback = 0;
		view.t3.state = T3_CAMPED;
		view.t3.reg = T3_REG_OK;
		view.t3.other = 0;
		view.t3.other_fid = 0;
		view.t3.refused = false;
		view.t3.requesting = false;
		view.t3.in_phone = false;
		if (strcmp(arg, "hunt") == 0) {
			view.t3.state = T3_HUNT;
		} else if (strcmp(arg, "failbusy") == 0 || strcmp(arg, "failnoanswer") == 0) {
			view.t3.why = arg[4] == 'b' ? RADIO_TRUNK_WHY_SYS_BUSY : RADIO_TRUNK_WHY_UNANSWERED;
			view.t3.fails++;
		} else if (strcmp(arg, "otherkind") == 0 || strcmp(arg, "denyotherkind") == 0) {
			view.t3.state = T3_HUNT;
			view.t3.other_fid = 0x06;
			if (arg[0] == 'd') {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_TRUNK;
				view.t3.why = RADIO_TRUNK_WHY_OTHER_KIND;
			}
		} else if (strcmp(arg, "other") == 0 || strcmp(arg, "denyother") == 0) {
			t3_syscode_t c = { T3_MODEL_HUGE, 0, 83, T3_PAR_AB };
			view.t3.state = T3_HUNT;
			view.t3.other = t3_syscode_join(&c);
			if (arg[0] == 'd') {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_TRUNK;
				view.t3.why = RADIO_TRUNK_WHY_OTHER_SYS;
			}
		} else if (strcmp(arg, "regrefused") == 0 || strcmp(arg, "denyreg") == 0) {
			view.t3.state = T3_HUNT;
			view.t3.refused = true;
			if (arg[0] == 'd') {
				view.state = RS_TX_DENIED;
				view.tx_deny = TXDENY_TRUNK;
				view.t3.why = RADIO_TRUNK_WHY_REG_REFUSED;
			}
		} else if (strcmp(arg, "denyunmapped") == 0) {
			view.state = RS_TX_DENIED;
			view.tx_deny = TXDENY_TRUNK;
			view.t3.why = RADIO_TRUNK_WHY_UNMAPPED;
			view.t3.unmapped = 311;
		} else if (strcmp(arg, "follow") == 0) {
			view.t3.state = T3_FOLLOW;
		} else if (strcmp(arg, "phone") == 0) {	// following a telephone call
			view.t3.state = T3_FOLLOW;
			view.t3.in_phone = true;
		} else if (strcmp(arg, "requesting") == 0) {
			view.t3.requesting = true;
		} else if (strcmp(arg, "grantwait") == 0) {	// PTT held, the grant not come yet: not keyed
			view.t3.requesting = true;
			view.state = RS_IDLE;
		} else if (strcmp(arg, "refused") == 0) {
			view.t3.reg = T3_REG_DENIED;
		} else if (strcmp(arg, "fallback") == 0) {
			view.t3.on = false;
			view.t3.fallback = 1;
			view.t3.fallbacks++;
		} else if (strcmp(arg, "back") == 0) {
			view.t3.backs++;
		} else if (strcmp(arg, "pollfail") == 0) {
			view.t3.poll_fails++;
		}
		serial++;
		advance(100);
		return true;
	}
#endif
	if (strcmp(t, "dlpos") == 0 && arg != NULL) {	// the debug link (or any other task) asks for channel position N
		radio_req_zone_pos((uint16_t)(atoi(arg) - 1));
		advance(100);
		return true;
	}
	if (strcmp(t, "dldual") == 0 && arg != NULL && view.scan == 0) {	// the debug link's scan dual: the channel
		sim_dual[0] = (ui_dual_ref_t){ view.vfo, view.zone_index,	// here (A, selected) and position N
					       view.vfo ? view.vfo_index : view.zone_pos };
		sim_dual[1] = (ui_dual_ref_t){ false, view.zone_index, (uint16_t)(atoi(arg) - 1) };
		sim_sel = 0;
		sim_at = 0;
		view.dual_sel = 0;
		view.scan = 3;
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "dlstop") == 0) {	// the debug link's scan stop: dual watch ends on the selected channel, counted
		if (view.scan == 3) {
			sim_tune(sim_sel);
			view.scan = 0;
			view.dual_stops++;
			changed();
		}
		advance(100);
		return true;
	}
	if (strcmp(t, "dlsel") == 0 && arg != NULL && view.scan == 3) {	// the debug link selects A or B
		sim_sel = arg[0] == 'b';
		view.dual_sel = sim_sel;
		changed();	// no UI tick here: a request right after it races the UI, as on the radio
		return true;
	}
	if (strcmp(t, "tune") == 0 && arg != NULL && (arg[0] == 'a' || arg[0] == 'b')) {	// dual watch: the receiver
		sim_tune(arg[0] == 'b');							// on A or B
		advance(100);
		return true;
	}
	if (strcmp(t, "hop") == 0 && arg != NULL && (arg[0] == 'a' || arg[0] == 'b')) {	// the same, just before the
		hop_next = arg[0] == 'b';	// next key: the UI reads the view the radio left, with no pass between (ui.c)
		return true;
	}
	if (strcmp(t, "busy") == 0 && arg != NULL) {	// dual watch: the looks in the wait found a signal there
		view.dual_busy = arg[0] == 'a' ? 1 : arg[0] == 'b' ? 2 : 0;
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "dlmode") == 0 && arg != NULL) {	// the debug link sets the mode (DMR_FIELDS): fm, dmr, p25, nxdn, ysf or m17
		uint8_t mode = strcmp(arg, "p25") == 0 ? RADIO_MODE_P25 : strcmp(arg, "nxdn") == 0 ? RADIO_MODE_NXDN :
				 strcmp(arg, "ysf") == 0 ? RADIO_MODE_YSF : strcmp(arg, "m17") == 0 ? RADIO_MODE_M17 :
				 strcmp(arg, "dmr") == 0 ? RADIO_MODE_DMR : RADIO_MODE_FM;
		ui_svc_mode(mode);
#if CONFIG_M17 && CONFIG_M17_VOICE
		if (mode == RADIO_MODE_M17) {
			view.m17.flags = RADIO_M17_ON | RADIO_M17_VOICE_MEM;
			view.m17.fit = (uint16_t)(AIR_FIT_RX | AIR_FIT_TX);
		}
#endif
		advance(100);
		return true;
	}
#if CONFIG_M17
	if (strcmp(t, "m17rx") == 0 && arg != NULL) {
		char src[10], dst[10], flags[16];
		unsigned can;
		static const struct { const char *name; uint8_t state; } cases[] = {
			{ "voice", RADIO_M17_RX_VOICE }, { "other", RADIO_M17_RX_OTHER_CAN },
			{ "encrypted", RADIO_M17_RX_ENCRYPTED }, { "voice-data", RADIO_M17_RX_VOICE_DATA },
			{ "data", RADIO_M17_RX_DATA }, { "late", RADIO_M17_RX_UNKNOWN }, { "bert", RADIO_M17_RX_NONE },
#if CONFIG_M17_VOICE
			{ "nomem", RADIO_M17_RX_NO_MEM },
#endif
		};
		if (sscanf(arg, "%9[^,],%9[^,],%u,%15s", src, dst, &can, flags) != 4 || can > RADIO_M17_CAN_MAX) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		size_t i = 0;
		while (i < sizeof cases / sizeof cases[0] && strcmp(flags, cases[i].name) != 0)
			i++;
		if (i == sizeof cases / sizeof cases[0] || view.ch.mode != RADIO_MODE_M17) {
			snprintf(err, len, "bad %s mode or flags", t);
			return false;
		}
		view.state = RS_RX;
		view.m17.flags = RADIO_M17_ON | RADIO_M17_RX;
		view.m17.rx_state = cases[i].state;
		view.m17.rx_can = (uint8_t)can;
		str_copy(view.m17.caller, sizeof view.m17.caller, src);
		str_copy(view.m17.dest, sizeof view.m17.dest, dst);
		view.m17.via[0] = view.m17.meta[0] = '\0';
		if (view.m17.rx_state == RADIO_M17_RX_UNKNOWN) {
			view.m17.flags |= RADIO_M17_LATE;
			view.m17.rx_can = UINT8_MAX;
		}
		if (view.m17.rx_state == RADIO_M17_RX_UNKNOWN || view.m17.rx_state == RADIO_M17_RX_NONE)
			view.m17.caller[0] = view.m17.dest[0] = '\0';
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17type") == 0 && arg != NULL) {	// late LICH chunk 2, voice
		view.m17.rx_state = RADIO_M17_RX_VOICE;
		view.m17.rx_can = (uint8_t)atoi(arg);
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17link") == 0 && arg != NULL) {	// CRC-valid addresses from the full LICH
		if (sscanf(arg, "%9[^,],%9s", view.m17.caller, view.m17.dest) != 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17meta") == 0 && arg != NULL) {
		str_copy(view.m17.meta, sizeof view.m17.meta, arg);
		for (char *p = view.m17.meta; *p; p++)
			if (*p == '_')
				*p = ' ';
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17via") == 0 && arg != NULL) {
		str_copy(view.m17.via, sizeof view.m17.via, arg);
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17end") == 0) {
		view.state = RS_IDLE;
		view.m17.flags = RADIO_M17_ON;
		view.m17.rx_state = RADIO_M17_RX_NONE;
		view.m17.caller[0] = view.m17.dest[0] = view.m17.via[0] = view.m17.meta[0] = '\0';
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17stored") == 0 && arg != NULL) {	// channel number and programmed destination
		unsigned number;
		char dst[RADIO_M17_CALL_LEN];
		channel_t ch;
		ui_air_conv_t air = { .m17.can = 3 };
		if (sscanf(arg, "%u,%9s", &number, dst) != 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		for (char *p = dst; *p != '\0'; p++)
			if (*p == '_')
				*p = ' ';
		if (!m17_dst_parse(dst, &air.m17.dst)) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		// The layout check replays gallery scripts with the built-in channels renumbered.
		if (worst && number >= 1 && number <= sizeof chans / sizeof chans[0])
			number += WORST_FIRST - 1u;
		if (!codeplug_channel((uint16_t)number, &ch)) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		ch.kind = CODEPLUG_KIND_M17;
		ch.mode = RADIO_MODE_DMR;	// the tag goes over the stand-in record
		if (!ui_svc_write_channel_air((uint16_t)number, &ch, 0, &air)) {
			snprintf(err, len, "no room for %s", t);
			return false;
		}
		sim_rec.codeplug_writes--;
		sim_m17_model = true;
		if (!view.vfo && view.channel_number == number)
			load_channel();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17vfo") == 0 && arg != NULL && view.vfo) {
		char dst[RADIO_M17_CALL_LEN];
		snprintf(dst, sizeof dst, "%s", arg);
		for (char *p = dst; *p != '\0'; p++)
			if (*p == '_')
				*p = ' ';
		if (!m17_dst_parse(dst, &sim_m17_vfo_dst[view.vfo_index])) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		sim_m17_model = true;
		advance(100);
		return true;
	}
	if (strcmp(t, "m17queuefail") == 0) {
		sim_m17_queue_fail = true;
		return true;
	}
	if (strcmp(t, "m17rxaddr") == 0 && arg != NULL) {
		snprintf(view.m17.dest, sizeof view.m17.dest, "%s", arg);
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17tx") == 0 && arg != NULL) {	// the destination PTT calls: can,text (a _ is a space)
		unsigned can = 0;
		char dst[10];
		if (sscanf(arg, "%u,%9s", &can, dst) != 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		for (char *p = dst; *p != '\0'; p++)
			if (*p == '_')
				*p = ' ';
		view.m17.can = (uint8_t)can;
		snprintf(view.m17.tx_dst, sizeof view.m17.tx_dst, "%s", dst);
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "m17deny") == 0 && arg != NULL) {	// call: no callsign. rx: the provider is receive-only
		view.state = RS_TX_DENIED;
		view.tx_deny = strcmp(arg, "rx") == 0 ? TXDENY_AIR_NO_TX : TXDENY_M17_CALL;
		changed();
		advance(100);
		return true;
	}
#if CONFIG_M17_VOICE
	if (strcmp(t, "m17voicemem") == 0 && arg != NULL) {
		if (strcmp(arg, "0") == 0)
			view.m17.flags &= (uint8_t)~RADIO_M17_VOICE_MEM;
		else if (strcmp(arg, "1") == 0)
			view.m17.flags |= RADIO_M17_VOICE_MEM;
		else {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		changed();
		advance(100);
		return true;
	}
#endif
#endif
	if (strcmp(t, "dlvfo") == 0) {	// the debug link tunes the VFO
		char *end = NULL;
		unsigned long hz = arg != NULL ? strtoul(arg, &end, 10) : 0;
		if (arg == NULL || end == arg || *end != '\0' || hz == 0) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		radio_req_vfo_set((uint32_t)hz);
		advance(100);
		return true;
	}
	if (strcmp(t, "dlsfr") == 0 && arg != NULL) {	// the debug link sets the VFO's SFR byte A (vfo_sfr_byte)
		ui_svc_vfo_sfr((uint8_t)strtoul(arg, NULL, 0));
		advance(100);
		return true;
	}
	if (strcmp(t, "chhz") == 0) {		// stored channel n is an FM channel on hz
		unsigned n = 0, hz = 0;
		channel_t c;
		if (arg == NULL || sscanf(arg, "%u,%u", &n, &hz) != 2 || !codeplug_channel((uint16_t)n, &c)) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		c.kind = CODEPLUG_KIND_NONE;	// a plain FM channel, whatever chkind made it
		c.mode = RADIO_MODE_FM;
		c.rx_hz = c.tx_hz = hz;
		if (sim_write((uint16_t)n, &c) < 0) {
			snprintf(err, len, "no room for %s", t);
			return false;
		}
		sim_rec.codeplug_writes--;	// the codeplug as found, not a write of the UI's
		return true;
	}
	if (strcmp(t, "chsq") == 0) {
		unsigned n = 0, level = 0;
		channel_t c;
		bool parsed = arg != NULL && sscanf(arg, "%u,%u", &n, &level) == 2 && level <= 9;
		if (n == 0)
			n = view.channel_number;
		if (!parsed || !codeplug_channel((uint16_t)n, &c)) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		c.squelch = (uint8_t)level;
		if (sim_write((uint16_t)n, &c) < 0) {
			snprintf(err, len, "no room for %s", t);
			return false;
		}
		sim_rec.codeplug_writes--;	// the codeplug as found, not a write of the UI's
		return true;
	}
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF
	if (strcmp(t, "chcode") == 0) {		// stored channel n's NAC, RAN or DG-ID
		unsigned n = 0;
		char k[8] = "";
		channel_t c;
		int e = -1;
		int writes = sim_rec.codeplug_writes;
		if (arg == NULL || sscanf(arg, "%u,%7s", &n, k) != 2 || !codeplug_channel((uint16_t)n, &c) ||
		    (e = sim_write((uint16_t)n, &c)) < 0) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		unsigned code = (unsigned)strtoul(k, NULL, c.kind == CODEPLUG_KIND_P25 ? 16 : 10);
		memset(&sim_edits[e].air, 0, sizeof sim_edits[e].air);
#if CONFIG_P25
		if (c.kind == CODEPLUG_KIND_P25)
			sim_edits[e].air.p25 = (p25_conv_t){ .rx_nac = (uint16_t)code, .tx_nac = (uint16_t)code };
#endif
#if CONFIG_NXDN
		if (c.kind == CODEPLUG_KIND_NXDN)
			sim_edits[e].air.nxdn = (nxdn_conv_t){ .rx_ran = (uint8_t)code, .tx_ran = (uint8_t)code };
#endif
#if CONFIG_YSF
		if (c.kind == CODEPLUG_KIND_YSF)
			sim_edits[e].air.ysf = (ysf_chan_t){ .rx_dgid = (uint8_t)code, .tx_dgid = (uint8_t)code };
#endif
		sim_edits[e].air_set = true;
		sim_rec.codeplug_writes = writes;	// the codeplug as found, not a write of the UI's
		return true;
	}
#endif
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_DMR_AES || CONFIG_YSF || CONFIG_M17
	if (strcmp(t, "chkind") == 0) {		// stored channel n's tag, over a stand-in DMR record
		unsigned n = 0;
		char k[8] = "";
		channel_t c;
		int end = 0;
		bool parsed = arg != NULL && sscanf(arg, "%u,%7[^,]%n", &n, k, &end) == 2;
		if (n == 0)
			n = view.channel_number;
		else if (worst && n < WORST_FIRST)
			n += WORST_FIRST - 1u;	// channel n's worst-case twin
		if (!parsed || !codeplug_channel((uint16_t)n, &c)) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		if (arg[end] == ',') {
			snprintf(c.name, sizeof c.name, "%s", arg + end + 1);
			for (char *ch = c.name; *ch; ch++)
				if (*ch == '_')
					*ch = ' ';
		}
		c.kind = strcmp(k, "aes") == 0 ? CODEPLUG_KIND_DMR_AES : strcmp(k, "ysf") == 0 ? CODEPLUG_KIND_YSF :
			strcmp(k, "nxdn") == 0 ? CODEPLUG_KIND_NXDN :
			strcmp(k, "m17") == 0 ? CODEPLUG_KIND_M17 :
			strcmp(k, "p25tr") == 0 ? CODEPLUG_KIND_P25_TRUNK : CODEPLUG_KIND_P25;
		c.mode = RADIO_MODE_DMR;
		if (sim_write((uint16_t)n, &c) < 0) {
			snprintf(err, len, "no room for %s", t);
			return false;
		}
		sim_rec.codeplug_writes--;	// the codeplug as found, not a write of the UI's
		return true;
	}
#endif
#if CONFIG_NXDN
	if (strcmp(t, "nxdnrx") == 0) {
		unsigned src = 0, dst = 0;
		char kind = 'g';
		if (arg == NULL || sscanf(arg, "%u,%u,%c", &src, &dst, &kind) < 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		view.nxdn.flags = (uint8_t)(RADIO_NXDN_ON | RADIO_NXDN_RX |
			(kind == 'e' || kind == 'p' ? RADIO_NXDN_ENC : 0) |
			(kind == 'e' ? 0 : RADIO_NXDN_PLAYED));
		view.nxdn.src = (uint16_t)src;
		view.nxdn.dst = (uint16_t)dst;
		view.state = RS_RX;
		view.rssi_dbm = -84;
		changed();
		advance(300);
		return true;
	}
#endif
#if CONFIG_YSF
	if (strcmp(t, "wxdx") == 0) {		// the node answers its status: in room 27299 TEST
		sim_wx.serial++;
		sim_wx.kind = YSF_WX_DX;
		sim_wx.connected = true;
		strcpy(sim_wx.node_name, "NODE");
		strcpy(sim_wx.node_call, "N0RPT");
		strcpy(sim_wx.room_id, "27299");
		strcpy(sim_wx.room_name, "TEST");
		changed();
		advance(100);
		return true;
	}
	// The node answers a list of N rooms (of 40), or a search's result of N (of 25 matches)
	if ((strcmp(t, "wxrooms") == 0 || strcmp(t, "wxsearch") == 0) && arg != NULL) {
		unsigned n = (unsigned)atoi(arg);
		sim_wx.serial++;
		sim_wx.kind = YSF_WX_ALL;
		sim_wx.search = t[2] == 's';
		sim_wx.rooms_first = sim_wx_first;
		sim_wx.rooms = (uint8_t)(n > YSF_WX_ROOMS ? YSF_WX_ROOMS : n);
		sim_wx.rooms_total = sim_wx.search ? 25 : 40;
		for (unsigned i = 0; i < sim_wx.rooms; i++) {
			snprintf(sim_wx_rooms[i].id, sizeof sim_wx_rooms[i].id, "%05u", 20000 + i);
			snprintf(sim_wx_rooms[i].name, sizeof sim_wx_rooms[i].name, "ROOM%u", i);
			sim_wx_rooms[i].users = (uint8_t)i;
		}
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "ysfgps") == 0) {
		unsigned m = 0, deg = 0;
		if (arg == NULL || sscanf(arg, "%u,%u", &m, &deg) != 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		view.ysf.gps_range = true;
		view.ysf.gps_dist_m = m;
		view.ysf.gps_bearing = (uint16_t)deg;
		changed();
		advance(300);
		return true;
	}
	if (strcmp(t, "ysftxgps") == 0 && arg != NULL) {
		view.ysf.tx_gps = strcmp(arg, "on") == 0;
		ui_svc_setting_set(UI_SET_POS_YSF_CALLS, strcmp(arg, "off") != 0);
		changed();
		advance(100);
		return true;
	}
	if (strcmp(t, "ysfend") == 0) {		// the YSF call heard ends
		view.ysf.flags = RADIO_YSF_ON;
		view.state = RS_IDLE;
		view.last_rx_ms = now_ms;
		changed();
		advance(300);
		return true;
	}
	if (strcmp(t, "ysfrx") == 0) {
		char call[RADIO_YSF_CALL_LEN + 1] = "";
		unsigned dgid = 0;
		char kind = 'p';
		if (arg == NULL || sscanf(arg, "%10[^,],%u,%c", call, &dgid, &kind) < 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		view.ysf.flags = (uint8_t)(RADIO_YSF_ON | RADIO_YSF_RX | (kind == 'v' || kind == 'd' ? RADIO_YSF_NOT_DN : 0) |
			(kind == 'd' ? RADIO_YSF_DATA : 0) | (kind == 'o' || kind == 'v' || kind == 'd' ? 0 : RADIO_YSF_PLAYED));
		view.ysf.rx_vw = kind == 'w';
		view.ysf.gps_range = false;
		strcpy(view.ysf.src, call);
		strcpy(view.ysf.src_rid, kind == 'e' ? "K7Q2Z" : "AB123");
		view.ysf.own = kind == 'e';
		view.ysf.dgid = (uint8_t)dgid;
		view.state = RS_RX;
		view.rssi_dbm = -84;
		changed();
		advance(300);
		return true;
	}
#endif
#if CONFIG_P25
	if (strcmp(t, "p25rx") == 0) {		// a P25 call: src,dst[,u|e|o] (unit call, encrypted, other talk group)
		unsigned src = 0, dst = 0;
		char kind = 'g';
		if (arg == NULL || sscanf(arg, "%u,%u,%c", &src, &dst, &kind) < 2) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		view.p25.flags = (uint8_t)((view.p25.flags & RADIO_P25_TALK_UNIT) | RADIO_P25_ON | RADIO_P25_RX |
			(kind == 'u' ? RADIO_P25_UNIT : 0) | (kind == 'e' ? RADIO_P25_ENC : 0) |
			(kind == 'e' || kind == 'o' ? 0 : RADIO_P25_PLAYED));
		view.p25.src = src;
		view.p25.dst = dst;
		view.state = RS_RX;
		view.rssi_dbm = -84;
		changed();
		advance(300);
		return true;
	}
#if CONFIG_P25_TRUNK
	if (strcmp(t, "p25t") == 0) {
		unsigned st = 0, tg = 0, reg = 0, tx = 0, why = 0, p2 = 0;
		if (arg == NULL || sscanf(arg, "%u,%u,%u,%u,%u,%u", &st, &tg, &reg, &tx, &why, &p2) < 1 ||
		    st > RADIO_P25_TRUNK_VOICE) {
			snprintf(err, len, "bad %s", t);
			return false;
		}
		view.ch.mode = RADIO_MODE_P25;
		view.ch.kind = CODEPLUG_KIND_P25_TRUNK;
		view.ch.rx_only = true;
		view.p25.flags = RADIO_P25_ON | (tx ? RADIO_P25_TRUNK_TX : 0);
		view.p25.trunk = (uint8_t)st;
		view.p25.treg = (uint8_t)reg;
		view.p25.tsys_ok = reg != P25_REG_BLOCKED;	// the identity checked (before that it reads as being found)
		view.p25.p2 = (uint8_t)p2;
		view.p25.dst = tg;
		if (why) {
			view.state = RS_TX_DENIED;
			view.tx_deny = TXDENY_TRUNK;
			view.p25.twhy = (uint8_t)why;
		}
		changed();
		advance(100);
		return true;
	}
#endif
	if (strcmp(t, "p25rxend") == 0) {
		view.p25.flags &= (uint8_t)~(RADIO_P25_RX | RADIO_P25_PLAYED | RADIO_P25_ENC);
		view.state = RS_IDLE;
		view.last_rx_ms = now_ms;
		changed();
		advance(200);
		return true;
	}
#endif
#if CONFIG_THERMAL
	if (strcmp(t, "heat") == 0 && arg != NULL) {	// the radio core's over-temperature level: ok, warn (a banner), halt
		bool warn = strcmp(arg, "warn") == 0, halt = strcmp(arg, "halt") == 0;
		if (!warn && !halt && strcmp(arg, "ok") != 0) {
			snprintf(err, len, "%s: ok, warn or halt", t);
			return false;
		}
		view.thermal = halt ? RADIO_THERM_HALT : warn ? RADIO_THERM_WARN : RADIO_THERM_OK;
		view.temp_c10 = halt ? 1012 : warn ? 871 : 450;
		view.thermal_popups = (uint8_t)(view.thermal_popups + warn);
		view.thermal_warnings = (uint16_t)(view.thermal_warnings + warn);
		view.thermal_off = halt;
		changed();
		advance(300);
		return true;
	}
#endif
	if (strcmp(t, "fmrx") == 0) {		// an FM signal opens the squelch; fmrxend closes it
		view.state = RS_RX;
		view.rssi_dbm = -84;
		changed();
		advance(300);
		return true;
	}
	if (strcmp(t, "fmrxend") == 0) {
		view.state = RS_IDLE;
		view.last_rx_ms = now_ms;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "rxend") == 0) {
		rx_end();
		advance(200);
		return true;
	}
#if CONFIG_M17 && CONFIG_M17_PACKET
	if (strcmp(t, "m17messages") == 0) {
		m17_messages = true;
		return true;
	}
	if (strcmp(t, "m17nopacket") == 0) {
		m17_messages = false;
		return true;
	}
	if (strcmp(t, "m17txfit") == 0) {
		sim_m17_tx_fit = true;
		m17_messages = true;
		advance(100);
		return true;
	}
	if (strcmp(t, "m17notx") == 0) {
		sim_m17_tx_fit = false;
		view.m17.fit = (uint16_t)AIR_FIT_RX;
		advance(100);
		return true;
	}
	if (strcmp(t, "m17rxonly") == 0) {
		sim_m17_rx_only = true;
		advance(100);
		return true;
	}
	if (strcmp(t, "m17nocall") == 0) {
		sim_m17_nocall = true;
		return true;
	}
	if (strcmp(t, "m17slot") == 0) {
		sim_m17_slot = true;
		return true;
	}
	if (strcmp(t, "m17result") == 0 && arg != NULL) {
		static const struct { const char *name; uint8_t reason; } reasons[] = {
			{ "sent", RADIO_M17_MSG_TX_SENT }, { "busy", RADIO_M17_MSG_TX_BUSY },
			{ "refused", RADIO_M17_MSG_TX_REFUSED }, { "failed", RADIO_M17_MSG_TX_FAILED },
			{ "context", RADIO_M17_MSG_TX_CONTEXT }, { "address", RADIO_M17_MSG_TX_ADDRESS },
			{ "fit", RADIO_M17_MSG_TX_FIT }, { "guard", RADIO_M17_MSG_TX_GUARD },
			{ "timeout", RADIO_M17_MSG_TX_TIMEOUT },
		};
		size_t i = 0;
		while (i < sizeof reasons / sizeof reasons[0] && strcmp(arg, reasons[i].name) != 0)
			i++;
		if (i == sizeof reasons / sizeof reasons[0] || !sim_m17_pending) {
			snprintf(err, len, "bad m17result");
			return false;
		}
		sim_m17_result = reasons[i].reason;
		advance(100);
		return true;
	}
	if (strcmp(t, "m17msg") == 0 && arg != NULL) {
		char call[10], text[UI_MSG_TEXT_MAX + 1], extra;
		int cut;
		if (sscanf(arg, "%9[^,],%143[^,],%d%c", call, text, &cut, &extra) != 3 || (cut != 0 && cut != 1)) {
			snprintf(err, len, "bad m17msg");
			return false;
		}
		for (char *p = text; *p; p++)
			if (*p == '_')
				*p = ' ';
		m17_messages = true;
		add_m17_message(call, text, cut != 0);
		advance(200);
		return true;
	}
#endif
	if (strcmp(t, "msg") == 0 && arg != NULL) {
		char text[UI_MSG_TEXT_MAX + 1];
		unsigned src = 0;
		if (sscanf(arg, "%u,%143[^\n]", &src, text) != 2) {
			snprintf(err, len, "bad msg");
			return false;
		}
		for (char *p = text; *p; p++)
			if (*p == '_')
				*p = ' ';
		add_message(src, text);
		advance(200);
		return true;
	}
	if ((strcmp(t, "alert") == 0 || strcmp(t, "emergency") == 0 || strcmp(t, "privcall") == 0) && arg != NULL) {
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = t[0] == 'a' ? UI_EV_CALL_ALERT : t[0] == 'e' ? UI_EV_EMERGENCY : UI_EV_PRIVATE_CALL;
		ev.id = (uint32_t)atoi(arg);
		const char *name = strchr(arg, ',');
		strncpy(ev.name, name != NULL ? name + 1 : contact_name(ev.id, false), sizeof ev.name - 1);
		for (char *p = ev.name; *p; p++)
			if (*p == '_')
				*p = ' ';
		ui_notify(&ev);
		advance(200);
		return true;
	}
	if (strcmp(t, "zoneoffer") == 0 && arg != NULL) {
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		zs_sim.pending = true;
		zs_sim.channel = strstr(arg, ",c") != NULL;
		zs_sim.src = (uint32_t)atoi(arg);
		zs_sim.serial++;
		ev.kind = UI_EV_ZONE_OFFER;
		ev.id = zs_sim.src;
		ev.index = zs_sim.channel;
		strcpy(ev.name, contact_name(ev.id, false));
		strcpy(ev.text, zs_sim.channel ? "Channel Club rpt" : "Zone Club net, 6 channels");
		ui_notify(&ev);
		advance(200);
		return true;
	}
	if (strcmp(t, "zoneexpire") == 0) {
		zs_sim.pending = false;
		advance(200);
		return true;
	}
	if (strcmp(t, "aprs") == 0 && arg != NULL) {	// aprs:off (not built), aprs:nocall, aprs:nopos, aprs:custom (a custom frequency set)
		aprs_sim.off = strcmp(arg, "off") == 0;
		aprs_sim.no_call = strcmp(arg, "nocall") == 0;
		aprs_sim.message = strcmp(arg, "message") == 0;
		if (aprs_sim.message)
			aprs_sim.message_ms = now_ms;
		aprs_sim.no_pos = strcmp(arg, "nopos") == 0;
		aprs_sim.reordered = strcmp(arg, "reorder") == 0;
		aprs_sim.evicted = strcmp(arg, "evict") == 0;
		aprs_sim.no_speed = strcmp(arg, "nospeed") == 0 || strcmp(arg, "speedunknown") == 0;
		aprs_sim.no_course = strcmp(arg, "nospeed") == 0 || strcmp(arg, "courseunknown") == 0;
		aprs_sim.zero_motion = strcmp(arg, "zero") == 0;
		aprs_sim.no_station_pos = strcmp(arg, "stationnopos") == 0;
		aprs_sim.same_age = strcmp(arg, "sameage") == 0;
		aprs_sim.empty_text = strcmp(arg, "emptytext") == 0;
		aprs_sim.long_text = strcmp(arg, "longtext") == 0;
		if (strcmp(arg, "heard") == 0) {
			ui_push(SCR_APRS_HEARD, 0);
			advance(200);
		}
		if (strcmp(arg, "custom") == 0)
			aprs_sim.cfg.freq_hz = 144930000;
		return true;
	}
	if (strcmp(t, "crash") == 0 && arg != NULL) {	// crash:on, crash:ask, crash:auto (see crash_sim)
		crash_sim.have = true;
		crash_sim.seen = crash_sim.sent = false;
		if (strcmp(arg, "on") != 0) {
			ui_svc_setting_set(UI_SET_CRASH_MODE, strcmp(arg, "ask") == 0 ? UI_CRASH_SEND_ASK : UI_CRASH_SEND_AUTO);
			ui_svc_setting_set(UI_SET_CRASH_CONTACT, 1);
		}
		return true;
	}
	if (strcmp(t, "crashtx") == 0 && arg != NULL) {	// crashtx:ok, crashtx:refuse, crashtx:fail (see crash_sim)
		crash_sim.tx_mode = strcmp(arg, "refuse") == 0 ? CRASH_TX_SIM_REFUSE :
				    strcmp(arg, "fail") == 0 ? CRASH_TX_SIM_FAIL : CRASH_TX_SIM_OK;
		return true;
	}
#if CONFIG_FOTA
	if (strcmp(t, "fota") == 0 && arg != NULL) {
		fota_sim = strcmp(arg, "none") == 0 ? UI_FOTA_NONE : strcmp(arg, "verify") == 0 ? UI_FOTA_VERIFYING :
			  strcmp(arg, "install") == 0 ? UI_FOTA_INSTALLING : UI_FOTA_RECEIVING;
		if (fota_sim == UI_FOTA_RECEIVING)
			fota_pct = (uint8_t)atoi(arg);
		fota_step++;
		advance(100);
		return true;
	}
#endif
	if (strcmp(t, "usbnet") == 0 && arg != NULL) {
		usb_net = strcmp(arg, "off") != 0;
		usb_up = strcmp(arg, "up") == 0;
		// No changed(): the radio's view doesn't change with the USB link, the UI's own poll must see it
		advance(100);
		return true;
	}
	if (strcmp(t, "hotspot") == 0 && arg != NULL) {
		hotspot_on = strcmp(arg, "on") == 0;
		if (hotspot_on && view.scan != 0)
			view.scan = 0;	// as the radio core: hotspot mode ends any scan, dual watch too
		advance(300);
		return true;
	}
	if (strcmp(t, "reboot") == 0) {		// power off and on: the screens start over, the settings stay
		to_selected();	// the saved position is the selected channel's (radio-features.md 2.1)
		view.scan = 0;
		ui_app_init(&view);
		advance(200);
		return true;
	}
	if (strcmp(t, "splash") == 0) {		// the boot screen (last in a script: nothing redraws over it)
		if (arg != NULL && strcmp(arg, "loader") == 0) {	// the stub entry's (stub_entry.c show_banner)
			ui_draw_splash(board.name, "a1b2c3d4", tr(STUB_ENTRY_LINE1), tr(STUB_ENTRY_LINE2));
			return true;
		}
		char l1[17], l2[17];
		ui_svc_boot_text(l1, l2);
		ui_draw_splash(board.name, "a1b2c3d4", l1, l2);
		return true;
	}
	if (strcmp(t, "offfailed") == 0) {	// the housekeeping task couldn't switch off (the knob holds the supply)
		ui_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = UI_EV_POWER_OFF_FAILED;
		ui_notify(&ev);
		advance(200);
		return true;
	}
#if CONFIG_DMR_AES
	if (strcmp(t, "aeskeys") == 0) {
		sim_aes_keys = true;
		return true;
	}
#endif
	if (strcmp(t, "datadeny") == 0 && arg != NULL) {
		static const struct { const char *name; uint8_t code; } codes[] = {
			{ "none", TXDENY_NONE }, { "aes_key", TXDENY_AES_KEY }, { "not_dmr", TXDENY_NOT_DMR },
			{ "data_encrypted", TXDENY_DATA_ENCRYPTED },
		};
		char *packet = strchr(arg, ',');
		if (packet != NULL)
			*packet++ = 0;
		bool known = false;
		for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
			if (strcmp(arg, codes[i].name) == 0) {
				view.data_deny = view.packet_deny = codes[i].code;
				known = true;
			}
		}
		for (size_t i = 0; packet != NULL && i < sizeof codes / sizeof codes[0]; i++) {
			if (strcmp(packet, codes[i].name) == 0)
				view.packet_deny = codes[i].code;
		}
		if (!known) {
			snprintf(err, len, "unknown datadeny %s", arg);
			return false;
		}
		changed();
		return true;
	}
	if (strcmp(t, "foreign") == 0) {	// the codeplug is another firmware's: the first edit asks
		sim_foreign = true;
		return true;
	}
	if (strcmp(t, "rxonly") == 0) {	// no band may transmit
		board.bands = rx_only_bands;
		board.band_count = sizeof rx_only_bands / sizeof rx_only_bands[0];
		return true;
	}
	if (strcmp(t, "variant") == 0) {
		board.variant_mismatch = variant_mismatch_yes;
		return true;
	}
	if (strcmp(t, "diaglines") == 0) {
		board.diag_line = long_diag_line;
		return true;
	}
	if (strcmp(t, "nobattery") == 0) {
		board.caps |= CAP_NO_BATTERY;
		advance(1100);
		return true;
	}
	if (strcmp(t, "supply") == 0 && arg != NULL) {
		board.caps |= CAP_NO_BATTERY;
		power.supply_mv = p_supply;
		view.supply_mv = (uint16_t)atoi(arg);
		advance(1100);
		return true;
	}
	if ((strcmp(t, "color") == 0 || strcmp(t, "strip") == 0 || strcmp(t, "theme") == 0 ||
			strcmp(t, "large") == 0) && arg != NULL) {
		bool color = t[0] == 'c', theme = t[0] == 't', large = t[0] == 'l';
		int v = color ? sim_color_find(arg) : theme ? sim_theme_find(arg) :
			strcmp(arg, "on") == 0 ? 1 : strcmp(arg, "off") == 0 ? 0 : -1;
		if (v < 0) {
			snprintf(err, len, "%s: no %s", t, arg);
			return false;
		}
		uint8_t id = color ? UI_SET_ACCENT : theme ? UI_SET_THEME : large ? UI_SET_LARGE_TEXT : UI_SET_STRIP;
		ui_svc_setting_set(id, v);
		ui_apply_setting(id, v);
		advance(200);
		return true;
	}
	if (strcmp(t, "charging") == 0 && arg != NULL) {
		sim_charging = strcmp(arg, "on") == 0;
		advance(1100);
		return true;
	}
	if (strcmp(t, "battery") == 0 && arg != NULL) {
		battery = (uint8_t)atoi(arg);
		advance(1100);
		return true;
	}
	if (strcmp(t, "shot") == 0 && arg != NULL) {
		if (shot_dir != NULL) {
			char path[512];
			advance(TICK_MS);
			ui_app_draw();
			snprintf(path, sizeof path, "%s/%s%s.png", shot_dir, shot_prefix ? shot_prefix : "", arg);
			if (!sim_save_png(path, 1)) {
				snprintf(err, len, "can't write %s", path);
				return false;
			}
		}
		return true;
	}
#if CONFIG_BT
	if (strcmp(t, "bt") == 0 && arg != NULL && (strcmp(arg, "data-off") == 0 || strcmp(arg, "data-on") == 0)) {
		sim_bt.no_data = strcmp(arg, "data-off") == 0;	// the module's serial data, gone or back
		return true;
	}
	if (strcmp(t, "bt") == 0 && arg != NULL && strcmp(arg, "ask-next") == 0) {	// the question moves to a headset
		sim_bt.linked[sim_bt.n_linked - 1u] = sim_bt_peer(10, HAL_BT_KIND_HEADSET, "Headset 2");
		return true;
	}
	if (strcmp(t, "bt") == 0 && arg != NULL) {	// bt:none, bt:off, bt:on, bt:ask, bt:serial, bt:empty (above bt_present)
		sim_bt_reset(arg);
		ui_svc_setting_set(UI_SET_BLUETOOTH, strcmp(arg, "on") == 0 || strcmp(arg, "ask") == 0 ||
						     strcmp(arg, "serial") == 0 || strcmp(arg, "empty") == 0);
		return true;
	}
#endif
	if (strcmp(t, "gps") == 0 && arg != NULL) {	// gps:none, gps:off, gps:search, gps:fix (above ui_svc_position)
		// Settings > Location > GPS: flows share the store
		ui_svc_setting_set(UI_SET_GPS, strcmp(arg, "off") != 0);
		if (strcmp(arg, "none") != 0) {
			sim_gps = strcmp(arg, "fix") == 0 ? SIM_GPS_FIX : SIM_GPS_SEARCH;
			board.caps |= CAP_GPS;
			board.gps = &sim_gps_hal;
		}
		for (int i = 0; i <= 1000 / TICK_MS; i++)	// the UI checks the GPS once a second
			step();
		return true;
	}
	if ((strcmp(t, "knob") == 0 || strcmp(t, "override") == 0) && arg != NULL) {
		// The level the radio core passed on (radio_view_t.volume) and where from: the knob a radio's MCU reads,
		// the debug link's override, or the stored step of a radio without a knob ("softvol"). "knob" also makes
		// this a radio whose MCU reads the knob; while the keys hold the level (ui_svc_volume_hold) the core
		// keeps it and only the knob's position moves
		int8_t level = (int8_t)atoi(arg);
		if (t[0] == 'k') {
			knob_radio = true;
			view.volume_knob = level;
		}
		if (t[0] != 'k' || !vol_held) {
			view.volume = level;
			view.volume_src = soft_volume ? RVOL_SOFT : t[0] == 'k' ? RVOL_KNOB : RVOL_OVERRIDE;
		}
		changed();
		step();
		return true;
	}
	if (strcmp(t, "knobb") == 0 && arg != NULL) {
		// A second knob, side B's (hal_power_t.volume_b): its position as the radio core passes it on
		view.volume_b = (int8_t)atoi(arg);
		changed();
		step();
		return true;
	}
	if (strcmp(t, "knobpos") == 0 && arg != NULL) {
		// A knob the MCU reads on a radio that can't set the level: only the position, volume_src RVOL_NONE
		view.volume_knob = (int8_t)atoi(arg);
		view.volume = -1;
		view.volume_src = RVOL_NONE;
		changed();
		step();
		return true;
	}
	if (strcmp(t, "softvol") == 0) {	// this radio has no volume knob: the board sets the speaker volume
		soft_volume = true;
		advance(200);
		return true;
	}
	if (strcmp(t, "am") == 0) {		// this radio receives air band AM (CAP_AM_RX), until the next reset
		board.caps |= CAP_AM_RX;
		board.radio = &am_radio;
		return true;
	}
	if (strcmp(t, "nosms") == 0) {
		no_sms = true;
		return true;
	}
	if (strcmp(t, "bcast") == 0) {		// this radio has a broadcast FM receiver
		bcast_rx = true;
		return true;
	}
	if (strcmp(t, "p25") == 0) {		// this radio runs P25
		p25_radio = true;
		return true;
	}
	if (strcmp(t, "nxdn") == 0) {		// this radio runs NXDN
		nxdn_radio = true;
		return true;
	}
	if (strcmp(t, "m17") == 0) {		// this radio runs M17
		m17_radio = true;
		return true;
	}
#if CONFIG_M17
	if (strcmp(t, "m17fail") == 0) {	// the next M17 callsign save fails
		sim_m17_fail = true;
		return true;
	}
#endif

	if (strcmp(t, "ysf") == 0) {		// this radio runs YSF
		ysf_radio = true;
		return true;
	}
#if CONFIG_YSF
	if (strcmp(t, "noysfcall") == 0) {	// no YSF callsign set: Home says so, PTT on YSF is refused
		sim_no_ysf_call = true;
		view.ysf.flags |= RADIO_YSF_NO_CALL;
		changed();
		return true;
	}
#endif
	if (strcmp(t, "hwopt") == 0) {		// this radio has hardware options (sim_hwopts)
		board.hwopts = sim_hwopts;
		board.hwopt_count = 2;
		return true;
	}
	if (strcmp(t, "m17contacts") == 0) {	// M17 contacts in the contact table; m17contacts:low puts them in the first free slots
		sim_m17_ct = true;
		sim_m17_ct1 = arg != NULL && strcmp(arg, "low") == 0 ? SIM_M17_CT_LOW : SIM_M17_CT1;
		sim_cp_serial++;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "trim") == 0) {		// this radio has a reference trim (hal_radio_t.ref_trim)
		ref_trim = true;
		return true;
	}
	if (strcmp(t, "contacts") == 0 && arg != NULL) {	// contacts:full, contacts:solid (no free slot at all), contacts:<n>
		full_solid = strcmp(arg, "solid") == 0;
		unsigned long n = strcmp(arg, "full") == 0 || full_solid ? CODEPLUG_CONTACTS_MAX : strtoul(arg, NULL, 10);
		if (n == 0 || n > CODEPLUG_CONTACTS_MAX) {
			snprintf(err, len, "contacts: full or 1..%u", (unsigned)CODEPLUG_CONTACTS_MAX);
			return false;
		}
		full_contacts = (uint16_t)n;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "channels") == 0 && arg != NULL && strcmp(arg, "full") == 0) {
		full_channels = true;
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "worst") == 0) {		// worst-case codeplug content from here on (sim_worst)
		sim_worst(true);
		advance(200);
		return true;
	}
#if CONFIG_SATELLITE_TLE
	if (strcmp(t, "satempty") == 0) {
		sim_satellite_empty = true;
		return true;
	}
	if (strcmp(t, "satagestale") == 0) {
		sim_satellite_tle_age_days = 14u;
		sim_satellite_test_id_offset++;
		return true;
	}
	if (strcmp(t, "satageadvance") == 0) {
		sim_satellite_tle_age_days = 14u;
		return true;
	}
	if (strcmp(t, "satagefresh") == 0) {
		sim_satellite_tle_age_days = 1u;
		return true;
	}
	if (strcmp(t, "satpredict") == 0) {
		sim_satellite_predicting = true;
		return true;
	}
	if (strcmp(t, "satdone") == 0) {
		sim_satellite_predicting = false;
		advance(200);
		return true;
	}
	if (strcmp(t, "satdoneok") == 0) {
		sim_satellite_predicting = false;
		input_event_t ev = { ACT_SELECT, GESTURE_PRESS, 0 };
		presses++;
		ui_app_key(&ev);
		advance(200);
		return true;
	}
	if (strcmp(t, "satnopasses") == 0) {
		sim_satellite_no_passes = true;
		return true;
	}
	if (strcmp(t, "satstopfail") == 0) {
		sim_satellite_stop_fails = true;
		return true;
	}
	if (strcmp(t, "satpathpending") == 0) {
		sim_satellite_path_pending = true;
		return true;
	}
	if (strcmp(t, "satlospending") == 0) {
		sim_satellite_los_pending = true;
		return true;
	}
	if (strcmp(t, "satfuturepass") == 0) {
		sim_satellite_future_pass = true;
		return true;
	}
#endif
	if (strcmp(t, "power") == 0 && arg != NULL) {	// power:<level>, the board's level index
		view.power = (uint8_t)atoi(arg);
		changed();
		advance(200);
		return true;
	}
	if (strcmp(t, "powercfg") == 0 && arg != NULL) {	// powercfg:<count>,<default>
		unsigned n = 0, d = 0;
		if (sscanf(arg, "%u,%u", &n, &d) == 2 && n > 0 && n <= sizeof power_names / sizeof power_names[0]) {
			board.power_count = (uint8_t)n;
			board.power_default = (uint8_t)d;
			return true;
		}
	}
	if (strcmp(t, "expect") == 0 && arg != NULL)
		return check(arg, err, len);
	return press(t, false, err, len);
}

const char *const sim_themes[SIM_THEME_COUNT] = { "dark", "light", "high_contrast", "night" };	// ui_theme_set's order

int sim_theme_find(const char *name)
{
	for (int i = 0; i < SIM_THEME_COUNT; i++)
		if (strcmp(name, sim_themes[i]) == 0)
			return i;
	return -1;
}

int sim_color_find(const char *name)
{
	// Settings > Display > Highlight color, lower case, a space as _ (gallery names are [A-Za-z0-9_])
	static const char *const names[UI_ACCENT_COUNT] = {
		[UI_ACCENT_DEFAULT] = "default", [UI_ACCENT_RED] = "red", [UI_ACCENT_ORANGE] = "orange",
		[UI_ACCENT_YELLOW] = "yellow", [UI_ACCENT_TEAL] = "teal", [UI_ACCENT_BLUE] = "light_blue",
		[UI_ACCENT_PURPLE] = "purple", [UI_ACCENT_PINK] = "pink",
	};
	for (int i = 0; i < UI_ACCENT_COUNT; i++)
		if (strcmp(name, names[i]) == 0)
			return i;
	return -1;
}

bool sim_run(const char *script, char *err, size_t err_len)
{
	char buf[1024];
	snprintf(buf, sizeof buf, "%s", script);
	char *save = NULL;
	for (char *t = strtok_r(buf, " \t\n", &save); t != NULL; t = strtok_r(NULL, " \t\n", &save)) {
		char tok[256];
		snprintf(tok, sizeof tok, "%s", t);
		if (!run_token(tok, err, err_len)) {
			char tmp[256];
			snprintf(tmp, sizeof tmp, "%s (at '%s', screen %s)", err, t, screen());
			snprintf(err, err_len, "%s", tmp);
			return false;
		}
	}
	(void)cur_map;
	return true;
}
