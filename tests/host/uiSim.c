// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UI host simulator's command line (docs/spec/ui.md 7):
//
//   uiSim [--geom 160x120i5|160x128|128x64|240x320|WxH[iN|m]] [--map K|M|V|F|P] [--scale N] [--out FILE.png]
//         [--script "ok 4 down ok expect:zone=1"] [--texts]
//                            --texts: after the script, every text still visible on the final frame, one JSON object
//                            a line, {"x0":..,"y0":..,"x1":..,"y1":..,"text":".."}: its cells in safe-area pixels at
//                            scale 1 (x1, y1 exclusive), as sim_live_texts holds them (tools/ui_before_after.py)
//   uiSim --gallery DIR      every screen at every display class: DIR/<geom>/<screen>.png, plus the contact sheets
//                            in DIR/sheets. A color page is drawn again in each highlight color UI_GALLERY_COLORS
//                            names (space separated, sim_color_find: "red yellow light_blue"), as
//                            <screen>__<color>.png right after it, on color displays only (none when it is unset).
//                            The theme pages are drawn again in the light, high-contrast and night themes too, as
//                            <screen>__light.png, <screen>__high_contrast.png and <screen>__night.png
//   uiSim --sheets DIR [GEOM] contact sheets only: DIR/<geom>.png, every gallery screen at 2x under its name in one
//                            palette PNG, at one display class or all of them (a quick layout audit)
//   uiSim --ellipsis [GEOM]  every text shortened with an ellipsis on the gallery screens and the settings pages
//                            (lists scrolled to their end), at one display class or all of them
//   uiSim --layout [GEOM]    the layout check (sim_layout_issues) on the gallery screens, the settings pages and
//                            the worst-case screens (longest names, IDs, aliases, messages, every status mark),
//                            normal and worst-case content, every display class, every theme on color ones: exit
//                            status 1 on any problem
//   uiSim --readability [GEOM] [--pitch MM] [--distance MM] [--glare G] [--theme NAME] [--all]
//                            contrast and size of every text on the final frame of each gallery screen, every display
//                            class or one, every theme on color ones or one: the texts below a threshold (READ_*), or
//                            all of them with --all. --pitch (pixel pitch, mm) adds each text's height in mm and arc
//                            minutes at --distance (mm, 400 when not given). A review aid: exit status 0
//   uiSim --strip FILE.png [--geom G] [--map M] [--scale N] --script "..."
//                            a journey in one image: the screen before the first token and after every counted press
//                            (keys, long presses, PTT) and every shot:, left to right, each under its step and token
//   uiSim --specimen DIR [GEOM] [--theme NAME]
//                            the tokens and type as the code draws them, DIR/<geom>_<theme>.png (1 bpp classes once,
//                            _mono): every ui_col token as a swatch with its value and its sample's contrast indoors and
//                            in daylight (G 0.5), every type role with its cell size, Home with every status mark. Prints
//                            the token values per theme as a Markdown table (docs/ux/visual-language.md 2)
//   --glare G                (with any of the above) daylight on the screen, as reflected luminance over the panel's
//                            white: 0 indoors (the default), 0.25 shade, 0.5 daylight, 1 sun on the glass. Washes out
//                            the PNGs --out, --sheets, --gallery, --strip and --specimen write, on color panels only (a
//                            reflective 1 bpp LCD doesn't wash out); --readability rates daylight contrast at it (0.5
//                            when not given)
//
// The script runs from Home after a reset (see tests/host/sim/ui_sim.c for the tokens); the screen at the end is
// written to --out. Exit status 1 if a key isn't on the key map or an expect: fails, 2 on a bad argument.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "sim/ui_sim.h"
#include "ui/ui_app.h"
#include "config.h"
#include "ui/ui_screens.h"
#include "ui/gfx.h"

// uiSim --readability. A model to calibrate against the radio outdoors, not measured limits
#define READ_MIN_INDOOR	4.5	// WCAG 2 AA contrast for text, (L1 + 0.05) / (L2 + 0.05)
#define READ_MIN_DAY	2.0	// daylight contrast (L1 + G) / (L2 + G): below it a text washes out at a glance
#define READ_MIN_ARCMIN	16.0	// ISO 9241-303's minimum character height; 20 and up to read it at a glance
#define READ_GLARE	0.5	// the report's daylight: no sun on the screen
#define READ_DISTANCE	400.0	// mm, a radio held at chest height
#define READ_INK_SHARE	0.03	// the ink is a color on at least this share of a text's cells, not an anti-aliased shade
#define READ_TEXTS	160	// texts per screen (the layout check's own limit)

// A message as long as a DMR message can be (143 characters): the message screen shortens it
#define LONG_SMS "Your_Special_Configuration_is:_Active_SMS:_LONG_SMS_Delay:_2.5_s_Retries:_3_Language:_English_" \
	"Time_zone:_UTC_Units:_metric_Echo:_off_Thanks."

// Screens for the gallery: a name and the script that reaches it from Home (zone 0, channel 3, a DMR channel)
static const struct { const char *name, *script; } gallery[] = {
	{ "boot", "splash" },
	{ "stub_entry", "splash:loader" },	// while the flashing tools have the radio (web flasher)
	{ "home_dmr", "" },
	{ "home_dmr_lastheard", "call:9991234,91,g wait:11000" },
	{ "home_reply", "call:9991234,91,g" },
	{ "home_fm", "down" },
	{ "home_temporary", "down quick 1 2 up back" },
	{ "home_vfo", "ok 4 up ok" },
	{ "home_vfo_entry", "ok 4 up ok 4 4 6" },
	{ "home_vfo_dmr", "ok 4 up ok quick 4 back" },
	{ "home_large_text", "ok 7 2 down down down down down ok long:back" },
	{ "home_monitor", "down mondown" },
	{ "home_plain", "strip:off" },	// Settings > Display > Filled status bar off
	{ "home_locked", "long:quick 5" },
	{ "home_usb_ip", "usbnet:on" },
	{ "home_usb_ip_up", "usbnet:up" },
	{ "rx_group", "rx:9991234,91,g,Q1ABC_Joe_-_Boston,_MA" },
	{ "rx_private", "rx:9995678,0,p" },
	{ "tx", "pttdown" },
	{ "tx_aprs", "aprstx" },
	{ "tx_private", "5 6 3 ok wait:5000 pttdown" },
	{ "tx_dtmf", "down pttdown dtmf:5551234#" },	// DTMF sent on FM (radio-features.md 3.7)
	{ "banner_message", "msg:9991234,Meet_at_the_north_lot_in_15_minutes._Bring_the_spare_battery." },
	{ "banner_call_alert", "alert:9995678" },
	{ "banner_radio_check", "call:9991234,91,g wait:11000 ctx 4 wait:1000" },
	{ "message_view", "msg:9991234,Meet_at_the_north_lot_in_15_minutes._Bring_the_spare_battery. ctx" },
	// a text the message screen shortens: Full message, and the whole text on its own page
	{ "message_long", "msg:9991234," LONG_SMS " ctx" },
	{ "message_read", "msg:9991234," LONG_SMS " ctx ok" },
	{ "quick_dmr", "quick" },
	{ "quick_fm", "down quick" },
	{ "quick_fm_squelch", "down quick 2 up" },
	{ "quick_cc_editor", "quick 3 7" },
	{ "quick_sun", "quick 9 wait:3000" },		// tile 9 after the highest brightness: Sun (color displays)
	{ "home_sun", "quick 9 quick wait:3000" },	// Home in Sun: the high-contrast theme at full light
	{ "quick_vfo_fm", "ok 4 up ok quick" },
	{ "home_copy_to_vfo", "down quick 4" },
	{ "quick_vfo_split", "ok 4 up ok quick 5 1 4 6 1" },
	{ "home_vfo_split_dmr", "ok 4 up ok quick 4 6 up ok back wait:5000" },	// the TX frequency in the top row
	{ "home_vfo_tx", "ok 4 up ok quick 5 up ok back pttdown" },	// FM: the TX frequency large, in red
	{ "home_vfo_dmr_tx", "ok 4 up ok quick 4 6 up ok back pttdown" },	// the call screen's TX line
	{ "quick_vfo_dmr", "ok 4 up ok quick 4" },
	{ "quick_vfo_cc_editor", "ok 4 up ok quick 4 3 7" },
	{ "find_name", "5 6 3" },
	{ "find_number", "3 1 0 0" },
	{ "find_channel", "1 2" },
	{ "find_frequency", "4 6 1 4 6 2" },	// Tune VFO to 461.462
	{ "find_new_contact", "9 9 9 9 8 7 6 down down" },	// Create contact 9999876
#if CONFIG_CONTACT_EDIT
	{ "contact_edit", "9 9 9 9 8 7 6 down down ok" },
	{ "contact_edit_save", "call:9991999,91,g wait:11000 ctx 7" },	// Save as contact from a caller's actions
#endif
	{ "caller_actions", "call:9991234,91,g wait:11000 ctx" },
	{ "compose", "call:9991234,91,g wait:11000 ctx 3" },
	{ "aprs_station", "wait:600000 aprs:heard ok" },
	{ "aprs_station_text", "aprs:heard ok up up" },
	{ "aprs_station_evicted", "aprs:heard ok aprs:evict down" },
	{ "hub", "ok" },
	{ "contacts", "ok 1" },
	{ "contacts_find", "ok 1 5 6" },
	{ "contact_actions", "ok 1 5 6 ctx" },
	{ "messages", "msg:9991234,Meet_at_the_north_lot msg:9995678,On_my_way wait:9000 ok 2" },
	{ "messages_empty", "ok 2" },
	{ "recent", "call:9991234,91,g call:9995678,3100,g call:9992222,0,p ok 3" },
	{ "zones", "ok 4" },
	{ "channels", "ok 5" },
	{ "channel", "ok 5 ok" },
	{ "channel_power", "ok 5 ok down down down down down ok enc+ enc+" },
	{ "channel_changed", "ok 5 ok down down down down down ok enc+ enc+ ok down down down ok" },
	{ "channel_rx_entry", "ok 5 ok down down down ok 4 4 6 0" },
	{ "channel_name", "ok 5 ok ok 4 4 4 wait:1200 6 6" },
	{ "channel_contact", "ok 5 ok down down down down down down down down down ok" },
	{ "channel_discard", "ok 5 ok down down down down down ok enc+ ok back" },
	{ "codeplug_foreign", "foreign quick 2 long:ok" },	// a save over another firmware's codeplug asks first
	{ "channel_new", "ok 5 up up up ok" },
	{ "channel_tone_entry", "ok 5 up up ok down down down down down down down down ok 8 8 5" },
	{ "channel_zones", "ok 5 ok up up up up ok" },
	{ "zones_new", "ok 4 down down down" },
#if CONFIG_ZONE_SHARE
	{ "channel_share", "ok 5 ok up up" },	// the channel editor's Share channel to...
#endif
	{ "zone_channels", "ok 4 ctx" },
#if CONFIG_ZONE_EDIT
	{ "zone_share_to", "ok 4 ctx down down ctx 5" },	// Channel actions' Share channel to...
	{ "zone_share_to_id", "ok 4 ctx down down ctx 5 9 9 9 9 8 7 6" },	// a typed ID that isn't a contact
	{ "zone_share_sending", "ok 4 ctx down down ctx 5 2 ok" },	// "Sending to ... via ..."
#else
	{ "zone_share", "ok 4 ctx down down ctx" },
	{ "zone_share_to", "ok 4 ctx down down ctx 1" },
#endif
	{ "banner_zone_offer", "zoneoffer:9991234" },
	{ "zone_offer", "zoneoffer:9991234 ctx" },
	{ "zone_offer_preview", "zoneoffer:9991234 ctx 2" },
	{ "zone_offer_ch", "zoneoffer:9991234,c ctx" },
	{ "tools_zone_offer", "zoneoffer:9991234 back ok 6 down down down down down down down down down" },	// Tools > Zones/Chs Received
	{ "zone_offer_channel", "zoneoffer:9991234,c ctx 1" },
	{ "zone_imported", "zoneoffer:9991234 ctx 1 wait:300" },
#if CONFIG_ZONE_EDIT
	// The zone editor (ui.md 2.2)
	{ "zone_actions", "ok 4 ctx ctx" },
	{ "zone_add", "ok 4 ctx 2 ok" },
	{ "zone_options", "ok 4 ctx up up up up ok" },
#if CONFIG_ZONE_SHARE
	{ "zone_delete", "ok 4 ctx up up up up ok 4" },	// after Share zone to...
#else
	{ "zone_delete", "ok 4 ctx up up up up ok 3" },
#endif
#endif
	{ "tools", "ok 6" },
#if CONFIG_SATELLITE_TLE
	{ "satellite_passes", "ok 6 9" },
	{ "satellite", "ok 6 9 ok" },
	{ "satellite_passes_predicting", "satpredict ok 6 9" },
	{ "satellite_tle_text", "ok 6 9 ok ctx" },
#endif
	{ "home_gps_off", "gps:off" },		// the status strip's GPS dish: off (hollow)
	{ "home_gps_search", "gps:search" },	// on, no fix (solid)
	{ "home_gps_fix", "gps:fix" },		// with a fix (waves)
	{ "position", "ok 6 2" },
	{ "gps_sky", "ok 6 2 2" },
	{ "gps_signal", "ok 6 2 3" },
	{ "gps_grid", "ok 6 2 4" },
	{ "hotspot_info", "ok 6 3" },
	{ "diagnostics", "ok 6 7" },
	{ "roaming", "ok 6 6 1 wait:4000" },
	{ "settings", "ok 7" },
	{ "settings_sound", "ok 7 1" },
	{ "settings_sound_tones", "ok 7 1 down down down down down down" },	// the tones (radio-features.md)
	{ "settings_display", "ok 7 2" },
	{ "settings_editor", "ok 7 2 ok up" },
	{ "settings_freq_trim", "trim ok 7 up ok up" },	// on a radio with a reference trim (radio-features.md 6.1)
	{ "freq_trim", "trim ok 7 up ok up ok ctx 4 5 ok" },
	{ "freq_trim_typing", "trim ok 7 up ok up ok 1 2" },
	{ "settings_signaling", "ok 7 up up ok" },	// Settings > Signaling tones (radio-features.md 4.3)
	{ "signaling_steps", "ok 7 up up ok down down down down down down ok" },
	{ "signaling_step_edit", "ok 7 up up ok down down down down down down ok ok 1 5 7 0" },
	{ "settings_advanced", "ok 7 up ok" },
	{ "factory_reset", "ok 7 up ok down down down ok" },
	{ "about", "ok 7 up ok ok" },
	{ "crash_log", "crash:on ok 7 up ok down down down down ok" },
	{ "crash_prompt", "crash:ask wait:2500" },
	{ "crash_send_to", "crash:on ok 7 up ok down down down down ok 2" },
	{ "talk_target_picker", "call:9991234,91,g tt" },
	{ "talk_target_picker_vfo", "ok 4 up ok quick 4 tt" },
	{ "scan_actions", "ok 6 1 ctx" },
#if CONFIG_DUAL_WATCH
	// Dual watch (docs/ux/dual-watch.md): A = channel 3, B = channel 5 of the zone unless the script picks another
	{ "dual_pick", "quick 7 ctx 3" },
	{ "dual_zones", "quick 7 ctx 3 up up up up ok" },
	{ "home_dual", "quick 7 ctx 3 5 ok wait:3000" },
	{ "home_dual_rx_b", "quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g tune:a call:9997777,3100,g wait:4000 tune:b rx:9991234,91,g wait:2500" },
	{ "home_dual_heard", "quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g tune:a call:9997777,3100,g wait:4000" },
	// The wait after a call on B: a look at A found a signal there
	{ "home_dual_busy", "quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g busy:a" },
	{ "home_dual_on_b", "quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g tune:a call:9997777,3100,g wait:4000 ctx 1 wait:3000" },
	{ "home_dual_tx", "quick 7 ctx 3 5 ok wait:3000 pttdown" },
	{ "home_dual_vfo", "quick 7 ctx 1 vfokey ctx 1 wait:3000" },
	{ "home_dual_vfo_entry", "quick 7 ctx 1 vfokey tune:a 1 4 6 5" },
	{ "home_dual_vfo_entry_large_text", "ok 7 2 down down down down down ok long:back quick 7 ctx 1 vfokey 1 4 6 5" },
	// A name that needs row 1 whole beside the PTT pill: the pill moves to row 3 where there is one
	{ "home_dual_pill_row3", "quick 7 ctx 1 wait:3000" },
	{ "home_dual_other_zone", "quick 7 ctx 1 zone+ ctx 1 wait:3000 tune:b fmrx" },
	{ "home_dual_fm", "quick 7 ctx 3 2 ok wait:3000" },
	{ "home_dual_large_text", "ok 7 2 down down down down down ok long:back quick 7 ctx 3 5 ok wait:3000 tune:b rx:9991234,91,g" },
	// A radio with a receiver per channel: calls on both at once, the second one muted
	{ "home_dual_two_rx", "receivers:2 quick 7 ctx 3 5 ok wait:3000 rxa:9991234,3100,g rxb:9997777,91,g wait:1000" },
	// Talking on B while a call arrives on A
	{ "home_dual_tx_b", "receivers:2 quick 7 ctx 3 5 ok wait:3000 ctx 1 wait:500 rxa:9991234,3100,g wait:1000 pttdown" },
	{ "home_dual_two_rx_large_text", "ok 7 2 down down down down down ok long:back receivers:2 quick 7 ctx 3 5 ok wait:3000 rxa:9991234,3100,g rxb:9997777,91,g wait:1000" },
	{ "home_dual_talk_back", "ok 7 3 down down down down down down ok long:back quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g wait:4000" },
	{ "dual_actions", "quick 7 ctx 3 5 ok wait:3000 tune:b call:9991234,91,g tune:a call:9997777,3100,g wait:4000 ctx" },
#endif
	{ "emergency", "emergency:9991234" },
	{ "incoming-call", "t3 dlpos:3 t3ring:101125" },
	{ "volume", "softvol volkey up up" },
#if CONFIG_VOLUME_BAR
	// A knob radio: the knob turned, over Home and over a call (#354)
	{ "volume_bar", "knob:50 knob:62" },
	{ "volume_bar_quick", "quick knob:50 knob:62" },	// Quick's tiles fill the bottom at 160x128: the strip
#if CONFIG_DMR
	{ "volume_bar_call", "rx:9991234,3100,g wait:500 knob:50 knob:31" },
#endif
#endif
#if CONFIG_DMR
	{ "dmr_id", "ok 7 0 ok" },		// Settings > My radio
	{ "dmr_id_entry", "ok 7 0 ok 3 1 0 9" },
#endif
	{ "volume_muted", "softvol volkey down down down down down down down down" },
	{ "hotspot", "hotspot:on" },
};

// More screens for --ellipsis: every settings group and the pages under them, lists scrolled through
#define DOWN12 " down down down down down down down down down down down down"
static const struct { const char *name, *script; } audit_extra[] = {
	{ "hub", "ok" DOWN12 },
	{ "tools", "ok 6" DOWN12 },
	{ "settings", "ok 7" DOWN12 },
	{ "settings_sound", "ok 7 1" DOWN12 },
	{ "settings_display", "ok 7 2" DOWN12 },
	{ "settings_talk", "ok 7 3" DOWN12 },
	{ "settings_privacy", "ok 7 4" DOWN12 },
	{ "settings_privacy_16", "ok 7 4 ok ok" },	// the 16-bit key type: its long name beside the row's label
	{ "settings_location", "ok 7 5" DOWN12 },
	{ "settings_connections", "ok 7 6" DOWN12 },
	{ "settings_power", "ok 7 7" DOWN12 },
	{ "settings_keys", "ok 7 8" DOWN12 },
	{ "settings_my_radio", "ok 7 0" DOWN12 },
	{ "settings_signaling", "ok 7 up up ok" DOWN12 },
	{ "settings_advanced", "ok 7 up ok" DOWN12 },
	{ "about_scrolled", "ok 7 up ok ok" DOWN12 DOWN12 },
	{ "codeplug", "ok 7 up ok down ok" },
	{ "battery", "ok 6 9" },
	{ "my_radio", "ok 7 0 ok" },
	{ "caller_actions", "call:9991234,91,g wait:11000 ctx" DOWN12 },
	{ "contact_actions", "ok 1 5 6 ctx" DOWN12 },
	{ "recent", "call:9991234,91,g call:9995678,3100,g call:9992222,0,p ok 3" DOWN12 },
	{ "quick_dmr_all", "quick" DOWN12 },
	{ "quick_fm_all", "down quick" DOWN12 },
	{ "picker", "call:9991234,91,g tt" DOWN12 },
};

// Worst-case screens for --layout (they run with sim_worst on, as the gallery screens do a second time)
#define LONG_MSG "Meet_at_the_north_lot_of_the_county_fairgrounds_at_1500._Bring_the_spare_battery,_the_mag_mount_" \
	"antenna_and_the_printed_ICS-205_for_the_net_control."
static const struct { const char *name, *script; } worst_screens[] = {
	{ "w_rx_alias", "rx:9999999,16776415,g,QD9ABC_Christopher_W,_Boston_MA" },
	{ "w_rx_unknown", "rx:9991999,16776414,g,QD9ABC_Christopher_W,_Boston_MA" },
	{ "w_rx_private", "rx:9998765,0,p" },
	{ "w_reply", "call:9999999,16776415,g" },
	{ "w_lastheard", "call:9999999,16776415,g wait:11000" },
	{ "w_lastheard_unknown", "call:9991999,16776414,g wait:11000" },
	{ "w_status_marks", "msg:9999999," LONG_MSG " msg:9998765,OK wait:9000 quick 5 6 back ok 6 1 power:3 "
		"battery:5 long:quick" },
	{ "w_fm_marks", "down quick 5 7 1 back battery:100" },
	{ "w_tx", "power:3 pttdown" },
	{ "w_tx_private", "9 9 9 9 9 9 9 ok wait:5000 pttdown" },
	{ "w_banner_message", "msg:9999999," LONG_MSG },
	{ "w_banner_unknown", "msg:9991999," LONG_MSG },
	{ "w_message_view", "msg:9999999," LONG_MSG " ctx" },
	{ "w_messages", "msg:9999999," LONG_MSG " msg:9991999,On_my_way wait:9000 ok 2" },
	{ "w_banner_alert", "alert:9999999" },
	{ "w_banner_check", "call:9999999,16776415,g wait:11000 ctx 4 wait:1000" },
	{ "w_caller_actions", "call:9999999,16776415,g wait:11000 ctx" },
	{ "w_compose", "call:9999999,16776415,g wait:11000 ctx 3" },
	{ "w_recent", "call:9999999,16776415,g call:9998765,9100091,g call:9991999,0,p call:9992999,16776414,g ok 3" },
	{ "w_picker", "call:9999999,16776415,g tt" },
	{ "w_contacts", "ok 1" },
	{ "w_contact_actions", "ok 1 ctx" },
	{ "w_find", "2 7" },
	{ "w_find_number", "1 6 7 7 6 4 1 5" },
	{ "w_channels", "ok 4" },
	{ "w_zone", "ok 4 ctx" },
	{ "w_zone_end", "ok 4 ctx up" },
#if CONFIG_ZONE_EDIT
	{ "w_zone_actions", "ok 4 ctx ctx" },
	{ "w_zone_delete", "ok 4 ctx up up up up ok 3" },
#endif
	{ "w_quick", "quick" },
	{ "w_quick_fm", "down quick" },
	{ "w_quick_cc", "quick 3 1 5" },
	{ "w_emergency", "emergency:9999999" },
	{ "w_emergency_unknown", "emergency:9991999" },
	{ "w_vfo", "ok 4 up ok 4 4 6 0 0 6 2 5 ok" },
	{ "w_vfo_entry", "ok 4 up ok 4 4 6 0 0 6 2" },
	{ "w_temporary", "quick 1 2 3 1 5 ok back" },
	{ "w_scan", "ok 6 1" },
	{ "w_lock_toast", "long:quick 5" },
	{ "w_large", "ok 7 2 down down down down down ok long:back" },
	{ "w_large_fm", "ok 7 2 down down down down down ok long:back down" },
	{ "w_off_banner", "offfailed" },
	{ "w_low_battery", "battery:5" },
	{ "w_hub_unread", "msg:9999999,OK msg:9998765,OK wait:9000 ok 6 1 ok" },
	{ "w_roaming", "ok 6 6 1 wait:4000" },
	{ "w_aprs", "ok 6 8" },
	{ "w_aprs_nocall", "aprs:nocall ok 6 8" },
	{ "w_fixed_position", "ok 7 5 down down ok 1 3 3 7 4 9 0 ok 2 8 4 3 8 8 0 down ok wait:3000" },
	{ "w_fixed_position_edit", "ok 7 5 down down ok 1 3 3 7" },
	{ "w_aprs_heard", "ok 6 8 up ok" },
	{ "w_aprs_station", "wait:600000 ok 6 8 up ok ok" },
	{ "w_aprs_station_text", "ok 6 8 up ok ok up up" },
	{ "w_aprs_station_evicted", "ok 6 8 up ok ok aprs:evict down" },
	{ "w_usb", "ok 6 4" },
	{ "w_sfr", "ok 6 5" },
	{ "w_satellite", "ok 6 9" },
	{ "w_my_radio", "ok 7 0 ok" },
	{ "w_codeplug", "ok 7 up ok down ok" },
	{ "w_settings_number", "ok 7 3 ok up" },
	{ "w_freq_trim", "trim ok 7 up ok up ok ctx 1 0 0 ok" },
	{ "w_settings_privacy", "ok 7 4 ok ok down ok up" },
	{ "w_settings_range", "ok 7 7 down down ok 9 9 ok" },
	{ "w_hotspot", "hotspot:on" },
	{ "w_hotspot_tx", "hotspot:on pttdown" },
};

// The layout check also counts texts shortened in the middle (gfx_text_fit) with the usability-test codeplug: a name
// or label of ordinary length must fit. A preview cut at its end (a message) is fine; so is worst-case content
static void audit_text(const char *s, char *o, size_t len, bool key);
static int layout_cut;
static char layout_cut_text[64];
static void layout_fit_hook(const char *src, const char *out)
{
	size_t n = strlen(out);
	if (n > 0 && (unsigned char)out[n - 1] != 0x80) {
		layout_cut++;
		audit_text(src, layout_cut_text, sizeof layout_cut_text, false);
	}
}

static int run_layout(const char *only)
{
	char err[256], found[SIM_LAYOUT_MAX][160];
	int problems = 0, screens = 0;
	const char *shots = getenv("RFOUNDRY_LAYOUT_SHOTS");
	for (int g = 0; g < sim_geom_count; g++) {
		if (only != NULL && strcmp(only, sim_geoms[g].name) != 0)
			continue;
		// Readability (principles.md 5): list rows and the status strip keep a pixel between them and the next
		// line on displays 100 px and higher, never squeezed to the font's bare cell to fit one more row
		sim_reset(&sim_geoms[g], SIM_MAP_K);
		const ui_layout_t *L = &ui_layout;
		// The status strip and the hint row are in their own font (larger than small on the 240 px class,
		// visual-language.md 4): the strip a pixel taller than it, the hint row its full height
		int pitch = L->small->h + (gfx_width() >= 220 ? 6 : gfx_height() >= UI_TALL_PX ? 3 : gfx_height() >= 100 ? 1 : 0);
		if (L->row_h < pitch || (gfx_height() >= 100 && L->strip_h < L->strip_f->h + 1) ||
		    L->strip_f->h < L->small->h || L->hint_f->h < L->small->h || gfx_height() - L->hint_y < L->hint_f->h) {
			printf("%-10s rows squeezed: row pitch %d (small font %d px high), strip %d (font %d), hint row %d (font %d)\n",
				sim_geoms[g].name, L->row_h, L->small->h, L->strip_h, L->strip_f->h, gfx_height() - L->hint_y,
				L->hint_f->h);
			problems++;
		}
		// Every theme on color displays (Settings > Display): a text in its background's color shows up only in one
		for (int th = 0; th < (sim_geoms[g].bpp == 1 ? 1 : SIM_THEME_COUNT); th++)
		for (int pass = 0; pass < 4; pass++) {
			size_t n = pass < 2 ? sizeof gallery / sizeof gallery[0] : pass == 2 ?
				sizeof audit_extra / sizeof audit_extra[0] : sizeof worst_screens / sizeof worst_screens[0];
			for (size_t i = 0; i < n; i++) {
				char name[96], script[1024];
				snprintf(name, sizeof name, "%s%s%s", th ? sim_themes[th] : "", th ? " " : "",
					 pass < 2 ? gallery[i].name : pass == 2 ? audit_extra[i].name : worst_screens[i].name);
				snprintf(script, sizeof script, "%s%s%s", th ? "theme:" : "", th ? sim_themes[th] : "",
					 th ? " " : "");
				size_t sl = strlen(script);
				snprintf(script + sl, sizeof script - sl, "%s", pass < 2 ? gallery[i].script : pass == 2 ?
					 audit_extra[i].script : worst_screens[i].script);
				sim_reset(&sim_geoms[g], SIM_MAP_K);
				if (pass == 1 || pass == 3)
					sim_worst(true);
				layout_cut = 0;
				sim_set_fit_hook(th == 0 && (pass == 0 || pass == 2) ? layout_fit_hook : NULL);
				bool ran = sim_run(script, err, sizeof err);
				sim_set_fit_hook(NULL);
				if (ran && layout_cut) {
					printf("%-10s %-20s shortened in the middle: \"%s\"\n", sim_geoms[g].name, name,
					       layout_cut_text);
					problems++;
				}
				if (!ran) {
					printf("FAIL %s %s: %s\n", sim_geoms[g].name, name, err);
					problems++;
					continue;
				}
				screens++;
				if (shots != NULL) {	// RFOUNDRY_LAYOUT_SHOTS=DIR: every screen checked, as DIR/<geom>/<name>.png
					char path[512];
					snprintf(path, sizeof path, "%s/%s", shots, sim_geoms[g].name);
					mkdir(shots, 0755);
					mkdir(path, 0755);
					snprintf(path, sizeof path, "%s/%s/%s%s%s%s%s.png", shots, sim_geoms[g].name,
						 th ? sim_themes[th] : "", th ? "_" : "", pass == 1 ? "worst_" : "", pass == 2 ? "x_" : "",
						 pass < 2 ? gallery[i].name : pass == 2 ? audit_extra[i].name : worst_screens[i].name);
					sim_save_png(path, 1);
				}
				int k = sim_layout_issues(found, SIM_LAYOUT_MAX);
				for (int j = 0; j < k; j++)
					printf("%-10s %s%-20s %s\n", sim_geoms[g].name, pass == 1 ? "worst " : "", name, found[j]);
				problems += k;
			}
		}
	}
	printf("# layout: %d screens checked, %d problems\n", screens, problems);
	return problems != 0;
}

static const char *audit_geom, *audit_screen;
static char audit_seen[512][96];
static int audit_seen_n, audit_total;
// Texts shortened while the script ran, with the screen they were on; only the final screen's are listed
static struct { char scr[24], key[64], src[64], out[64]; } audit_run[256];
static int audit_run_n;

// Printable copy: the ellipsis and the dot glyphs as UTF-8; digits as # when key (so ages count once)
static void audit_text(const char *s, char *o, size_t len, bool key)
{
	size_t n = 0;
	for (; *s && n + 4 < len; s++) {
		unsigned char c = (unsigned char)*s;
		if (c >= 0x80 && c <= 0x88) {
			const char *glyph = c == 0x80 ? "\xe2\x80\xa6" : c == 0x81 ? "\xc2\xb7" :
				c == 0x82 ? "\xe2\x86\x92" : c == 0x83 ? "\xc2\xb0" :
				c == 0x84 ? "\xe2\xa4\x92" : c == 0x85 ? "\xe2\xa4\x93" :
				c == 0x86 ? "\xe2\x86\xb5" : c == 0x87 ? "\xe2\x86\x91" : "\xe2\x86\x93";
			size_t bytes = c == 0x81 || c == 0x83 ? 2u : 3u;
			memcpy(o + n, glyph, bytes);
			n += bytes;
		} else {
			o[n++] = key && c >= '0' && c <= '9' ? '#' : (char)c;
		}
	}
	o[n] = 0;
}

static void audit_where(char *scr, size_t len)
{
	ui_app_status_t st;
	ui_app_status(&st);
	snprintf(scr, len, "%s|%u", st.screen, (unsigned)st.depth);
}

static void audit_hook(const char *src, const char *out)
{
	if (audit_run_n >= 256)
		return;
	audit_where(audit_run[audit_run_n].scr, sizeof audit_run[0].scr);
	audit_text(src, audit_run[audit_run_n].key, sizeof audit_run[0].key, true);
	audit_text(src, audit_run[audit_run_n].src, sizeof audit_run[0].src, false);
	audit_text(out, audit_run[audit_run_n].out, sizeof audit_run[0].out, false);
	audit_run_n++;
}

static void audit_flush(void)
{
	char scr[24], line[96];
	audit_where(scr, sizeof scr);
	for (int r = 0; r < audit_run_n; r++) {
		if (strcmp(audit_run[r].scr, scr) != 0)
			continue;
		snprintf(line, sizeof line, "%s|%s|%s", audit_geom, audit_screen, audit_run[r].key);
		bool seen = false;
		for (int i = 0; i < audit_seen_n && !seen; i++)
			seen = strcmp(audit_seen[i], line) == 0;
		if (seen)
			continue;
		if (audit_seen_n < 512)
			strcpy(audit_seen[audit_seen_n++], line);
		audit_total++;
		printf("%-10s %-22s \"%s\" -> \"%s\"\n", audit_geom, audit_screen, audit_run[r].src, audit_run[r].out);
	}
	audit_run_n = 0;
}

static int run_audit(const char *only)
{
	char err[256];
	sim_set_fit_hook(audit_hook);
	for (int g = 0; g < sim_geom_count; g++) {
		if (only != NULL && strcmp(only, sim_geoms[g].name) != 0)
			continue;
		audit_geom = sim_geoms[g].name;
		for (int pass = 0; pass < 2; pass++) {
			size_t n = pass == 0 ? sizeof gallery / sizeof gallery[0] : sizeof audit_extra / sizeof audit_extra[0];
			for (size_t i = 0; i < n; i++) {
				audit_screen = pass == 0 ? gallery[i].name : audit_extra[i].name;
				sim_reset(&sim_geoms[g], SIM_MAP_K);
				audit_run_n = 0;
				if (!sim_run(pass == 0 ? gallery[i].script : audit_extra[i].script, err, sizeof err))
					printf("FAIL %s %s: %s\n", audit_geom, audit_screen, err);
				audit_flush();
			}
		}
	}
	sim_set_fit_hook(NULL);
	printf("# %d texts shortened with an ellipsis\n", audit_total);
	return 0;
}

// Gallery screens drawn differently on color displays. G_COLOR: color displays only (on a monochrome one it would
// repeat another screen); G_COLORS: also once in each UI_GALLERY_COLORS highlight color, on color displays;
// G_THEMES: also in the light, high-contrast and night themes (Settings > Display), on color displays
#define G_COLOR		1u
#define G_COLORS	2u
#define G_THEMES	4u
static const struct { const char *name; unsigned flags; } gallery_color[] = {
	{ "home_dmr", G_COLORS | G_THEMES },	// the filled status bar (the default) in the color
	{ "home_plain", G_COLOR | G_THEMES },	// the plain strip's state pills
	{ "rx_group", G_THEMES },
	{ "tx", G_THEMES },
#if CONFIG_DUAL_WATCH
	{ "home_dual_rx_b", G_THEMES },
	{ "home_dual_two_rx", G_THEMES },
#endif
	{ "channels", G_COLORS | G_THEMES },	// the focus row in the color
	{ "settings_display", G_THEMES },
	{ "quick_sun", G_COLOR },	// no Sun on a monochrome screen: tile 9 goes round to the lowest level
	{ "home_sun", G_COLOR },
};

static unsigned gallery_flags(size_t i)
{
	for (size_t k = 0; k < sizeof gallery_color / sizeof gallery_color[0]; k++)
		if (strcmp(gallery_color[k].name, gallery[i].name) == 0)
			return gallery_color[k].flags;
	return 0;
}

// The gallery's highlight colors (UI_GALLERY_COLORS), in its order
static const char *gal_colors[8];
static int gal_ncolors;

static bool gallery_colors(void)
{
	static char buf[128];
	const char *env = getenv("UI_GALLERY_COLORS");
	snprintf(buf, sizeof buf, "%s", env != NULL ? env : "");
	gal_ncolors = 0;
	for (char *t = strtok(buf, " ,"); t != NULL; t = strtok(NULL, " ,")) {
		if (sim_color_find(t) < 0 || gal_ncolors == (int)(sizeof gal_colors / sizeof gal_colors[0])) {
			fprintf(stderr, "UI_GALLERY_COLORS: %s isn't a highlight color, or too many\n", t);
			return false;
		}
		gal_colors[gal_ncolors++] = t;
	}
	return true;
}

// Shots of a gallery screen: the screen itself, its highlight colors, then its themes after the dark one
#define GAL_SHOTS	(1 + gal_ncolors + SIM_THEME_COUNT - 1)

// Shot c of gallery screen i at display class g: c 0 the screen itself, 1.. its colors, then its themes. False: not
// at this class
static bool gallery_shot(size_t i, int c, const sim_geom_t *g, char *name, size_t nlen, char *script, size_t slen)
{
	unsigned flags = gallery_flags(i);
	bool theme = c > gal_ncolors;
	if (g->bpp == 1 && (c > 0 || (flags & G_COLOR)))
		return false;
	if (c > 0 && !(flags & (theme ? G_THEMES : G_COLORS)))
		return false;
	if (c == 0) {
		snprintf(name, nlen, "%s", gallery[i].name);
		snprintf(script, slen, "%s", gallery[i].script);
	} else {
		const char *v = theme ? sim_themes[c - gal_ncolors] : gal_colors[c - 1];
		snprintf(name, nlen, "%s__%s", gallery[i].name, v);
		snprintf(script, slen, "%s:%s %s", theme ? "theme" : "color", v, gallery[i].script);
	}
	return true;
}

// One display class's screens: DIR/<geom>/<screen>.png when shots, and the contact sheet (2x, every screen under its
// name) as SHEET_DIR/<geom>.png
static int render_geom(const sim_geom_t *g, const char *dir, bool shots, const char *sheet_dir)
{
	char path[512], err[256], name[64], script[512];
	int fails = 0, count = 0;
	size_t n = sizeof gallery / sizeof gallery[0];
	if (shots) {
		snprintf(path, sizeof path, "%s/%s", dir, g->name);
		mkdir(path, 0755);
	}
	for (size_t i = 0; i < n; i++)
		for (int c = 0; c < GAL_SHOTS; c++)
			count += gallery_shot(i, c, g, name, sizeof name, script, sizeof script);
	sim_sheet_begin(count, 2);
	for (size_t i = 0; i < n; i++) {
		for (int c = 0; c < GAL_SHOTS; c++) {
			if (!gallery_shot(i, c, g, name, sizeof name, script, sizeof script))
				continue;
			sim_reset(g, SIM_MAP_K);
			if (!sim_run(script, err, sizeof err)) {
				printf("FAIL gallery %s %s: %s\n", g->name, name, err);
				fails++;
				continue;
			}
			snprintf(path, sizeof path, "%s/%s/%s.png", dir, g->name, name);
			if (shots && !sim_save_png(path, 1)) {
				printf("FAIL can't write %s\n", path);
				fails++;
			}
			if (!sim_sheet_add(name)) {
				printf("FAIL sheet %s %s\n", g->name, name);
				fails++;
			}
		}
	}
	snprintf(path, sizeof path, "%s/%s.png", sheet_dir, g->name);
	if (!sim_sheet_save(path)) {
		printf("FAIL can't write %s\n", path);
		fails++;
	}
	return fails;
}

static int run_gallery(const char *dir)
{
	char sheets[512];
	int fails = 0;
	if (!gallery_colors())
		return 2;
	mkdir(dir, 0755);
	snprintf(sheets, sizeof sheets, "%s/sheets", dir);
	mkdir(sheets, 0755);
	for (int g = 0; g < sim_geom_count; g++)
		fails += render_geom(&sim_geoms[g], dir, true, sheets);
	printf("# gallery: %zu screens x %d display classes (color pages also in %d colors and %d themes) in %s, contact "
	       "sheets in %s\n", sizeof gallery / sizeof gallery[0], sim_geom_count, gal_ncolors, SIM_THEME_COUNT - 1, dir,
	       sheets);
	return fails != 0;
}

// Contact sheets only, at one display class (any geometry --geom takes) or every class
static int run_sheets(const char *dir, const char *geom)
{
	int fails = 0;
	if (!gallery_colors())
		return 2;
	mkdir(dir, 0755);
	if (geom != NULL) {
		const sim_geom_t *g = sim_geom_find(geom);
		if (g == NULL) {
			fprintf(stderr, "unknown geometry %s\n", geom);
			return 2;
		}
		fails += render_geom(g, dir, false, dir);
	} else {
		for (int g = 0; g < sim_geom_count; g++)
			fails += render_geom(&sim_geoms[g], dir, false, dir);
	}
	printf("# contact sheets in %s\n", dir);
	return fails != 0;
}

// --- daylight and readability ---

// An 8-bit sRGB channel in linear light (0..1), and back
static double srgb_linear(unsigned v)
{
	double c = v / 255.0;
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static unsigned linear_srgb(double l)
{
	double c = l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1 / 2.4) - 0.055;
	long v = lround(c * 255);
	return (unsigned)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Veiling reflection: a transmissive panel adds the ambient light its glass reflects to every pixel, G in units of
// its own white, so in linear light v' = (v + G) / (1 + G). Blacks rise toward the white, the white stays
static void set_glare(double g)
{
	static uint8_t lut[256];
	if (g <= 0) {
		sim_set_wash(NULL);	// no table: the PNGs stay byte for byte what they were
		return;
	}
	for (unsigned v = 0; v < 256; v++)
		lut[v] = (uint8_t)linear_srgb((srgb_linear(v) + g) / (1 + g));
	sim_set_wash(lut);
}

// A pixel as 8-bit RGB, widened from RGB565 the way ui_png.c does; a 1 bpp panel's ink black, its paper white
static void pixel_rgb(color_t c, bool mono, unsigned rgb[3])
{
	if (mono) {
		rgb[0] = rgb[1] = rgb[2] = c ? 0u : 255u;
		return;
	}
	rgb[0] = ((c >> 11) & 31) * 255u / 31;
	rgb[1] = ((c >> 5) & 63) * 255u / 63;
	rgb[2] = (c & 31) * 255u / 31;
}

// Relative luminance (WCAG 2): linear light weighted by the eye's response
static double luminance(color_t c, bool mono)
{
	unsigned rgb[3];
	pixel_rgb(c, mono, rgb);
	return 0.2126 * srgb_linear(rgb[0]) + 0.7152 * srgb_linear(rgb[1]) + 0.0722 * srgb_linear(rgb[2]);
}

// Contrast between two luminances with a veil v added to both: 0.05 is WCAG's flare indoors, G daylight's
static double contrast(double a, double b, double veil)
{
	return a > b ? (a + veil) / (b + veil) : (b + veil) / (a + veil);
}

static unsigned rgb_dist(color_t a, color_t b, bool mono)
{
	unsigned p[3], q[3], d = 0;
	pixel_rgb(a, mono, p);
	pixel_rgb(b, mono, q);
	for (int k = 0; k < 3; k++)
		d += (p[k] - q[k]) * (p[k] - q[k]);
	return d;
}

// One text's colors and size from its cells on the screen. The background is the commonest color; the ink the color,
// among those covering READ_INK_SHARE of the cells, that stands out most from it (anti-aliased fonts draw shades in
// between). The ink height runs from the first row to the last with a pixel nearer the ink than the background.
// False when the cells hold one color (the layout check reports an invisible text)
static bool read_text(const sim_text_t *t, bool mono, double glare, double *in, double *day, int *ink)
{
	int x0 = t->x0 > 0 ? t->x0 : 0, y0 = t->y0 > 0 ? t->y0 : 0;
	int x1 = t->x1 < gfx_width() ? t->x1 : gfx_width(), y1 = t->y1 < gfx_height() ? t->y1 : gfx_height();
	if (x0 >= x1 || y0 >= y1)
		return false;
	color_t col[64];
	int cnt[64], nc = 0, total = 0;
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			color_t c = gfx_get_pixel(x, y);
			int k = 0;
			while (k < nc && col[k] != c)
				k++;
			if (k == nc) {
				if (nc == (int)(sizeof col / sizeof col[0]))
					continue;	// a rare shade past the table: too few pixels to be the ink
				col[nc] = c;
				cnt[nc++] = 0;
			}
			cnt[k]++;
			total++;
		}
	}
	int bg = 0, fg = -1;
	for (int k = 1; k < nc; k++)
		if (cnt[k] > cnt[bg])
			bg = k;
	double lb = luminance(col[bg], mono), best = 0;
	for (int k = 0; k < nc; k++) {
		if (k == bg || cnt[k] < READ_INK_SHARE * total)
			continue;
		double r = contrast(luminance(col[k], mono), lb, 0.05);
		if (fg < 0 || r > best) {
			fg = k;
			best = r;
		}
	}
	if (fg < 0)
		return false;
	double lf = luminance(col[fg], mono);
	*in = contrast(lf, lb, 0.05);
	*day = contrast(lf, lb, glare);
	int first = -1, last = -1;
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			color_t c = gfx_get_pixel(x, y);
			if (rgb_dist(c, col[fg], mono) < rgb_dist(c, col[bg], mono)) {
				if (first < 0)
					first = y;
				last = y;
				break;
			}
		}
	}
	*ink = first < 0 ? 0 : last - first + 1;
	return true;
}

typedef struct {
	const char *geom;	// NULL: every display class
	int theme;		// -1: every theme
	double pitch, distance, glare;
	bool all;
} read_opts_t;

static int run_readability(const read_opts_t *o)
{
	char err[256], script[1024], text[48], quoted[52];
	static sim_text_t t[READ_TEXTS];
	int all_texts = 0, all_screens = 0, all_low = 0, all_day = 0, all_small = 0;
	const sim_geom_t *only = NULL;
	if (o->geom != NULL && (only = sim_geom_find(o->geom)) == NULL) {
		fprintf(stderr, "unknown geometry %s\n", o->geom);
		return 2;
	}
	for (int gi = 0; gi < (only != NULL ? 1 : sim_geom_count); gi++) {
		const sim_geom_t *g = only != NULL ? only : &sim_geoms[gi];
		bool mono = g->bpp == 1;
		for (int th = 0; th < (mono ? 1 : SIM_THEME_COUNT); th++) {
			if (!mono && o->theme >= 0 && th != o->theme)
				continue;
			const char *tname = mono ? "mono" : sim_themes[th];
			int texts = 0, screens = 0, low = 0, day = 0, small = 0;
			for (size_t i = 0; i < sizeof gallery / sizeof gallery[0]; i++) {
				if (mono && (gallery_flags(i) & G_COLOR))
					continue;	// the same screen as another one there
				snprintf(script, sizeof script, "%s%s%s%s", th ? "theme:" : "", th ? sim_themes[th] : "",
					 th ? " " : "", gallery[i].script);
				sim_reset(g, SIM_MAP_K);
				if (!sim_run(script, err, sizeof err)) {
					printf("FAIL %s %s %s: %s\n", g->name, tname, gallery[i].name, err);
					continue;
				}
				screens++;
				int n = sim_live_texts(t, READ_TEXTS);
				for (int k = 0; k < n; k++) {
					double in, dayc;
					int ink;
					if (!read_text(&t[k], mono, o->glare, &in, &dayc, &ink))
						continue;
					texts++;
					double mm = ink * o->pitch;
					double arcmin = atan(mm / o->distance) * 180.0 / M_PI * 60.0;
					bool f_low = in < READ_MIN_INDOOR, f_day = dayc < READ_MIN_DAY;
					bool f_small = o->pitch > 0 && arcmin < READ_MIN_ARCMIN;
					low += f_low;
					day += f_day;
					small += f_small;
					if (!o->all && !f_low && !f_day && !f_small)
						continue;
					// Printable as the layout check prints it: bytes outside ASCII as ~
					snprintf(text, sizeof text, "%s", t[k].s);
					for (char *p = text; *p; p++)
						if ((unsigned char)*p >= 0x80 || (unsigned char)*p < 0x20 || *p == '"')
							*p = '~';
					snprintf(quoted, sizeof quoted, "\"%s\"", text);
					printf("%-12s %-13s %-28s %-26s ink %2dpx", g->name, tname, gallery[i].name, quoted, ink);
					if (o->pitch > 0)
						printf(" %5.2fmm %4.1f'", mm, arcmin);
					printf("  in %4.1f:1  day %4.1f:1%s%s%s\n", in, dayc, f_low ? "  low" : "",
					       f_day ? (f_low ? " day" : "  day") : "",
					       f_small ? (f_low || f_day ? " small" : "  small") : "");
				}
			}
			printf("# readability %s %s: %d texts on %d screens; %d low, %d day", g->name, tname, texts, screens, low,
			       day);
			if (o->pitch > 0)
				printf(", %d small", small);
			printf("\n");
			all_texts += texts;
			all_screens += screens;
			all_low += low;
			all_day += day;
			all_small += small;
		}
	}
	printf("# readability: %d texts on %d screens; %d low (indoor < %.1f:1), %d day (glare %.2f, < %.1f:1)",
	       all_texts, all_screens, all_low, READ_MIN_INDOOR, all_day, o->glare, READ_MIN_DAY);
	if (o->pitch > 0)
		printf(", %d small (< %.0f' at %.0f mm)", all_small, READ_MIN_ARCMIN, o->distance);
	printf("\n");
	return 0;
}

// --- the journey strip ---

// A frame of the strip, labeled with its step and the token that led to it, cut to the cell's width (6 px a character)
static bool strip_add(int step, const char *token, int scale)
{
	char label[64];
	int max = gfx_width() * scale / 6;
	snprintf(label, sizeof label, "%d %s", step, token);
	if (max >= 0 && max < (int)sizeof label)
		label[max] = 0;
	return sim_sheet_add(label);
}

// The script from Home, one frame before the first token and one after every counted press (keys, long presses, PTT)
// and every shot:, left to right in one image: a whole task at a glance (docs/ux/refining.md 3). The first pass counts
// the frames the sheet needs; the simulation is deterministic, so the second draws the same ones
static int run_strip(const char *path, const sim_geom_t *g, sim_map_t map, const char *script, int scale)
{
	char buf[1024], tok[256], err[256];
	int frames = 0, fails = 0;
	bool ok = true;
	for (int pass = 0; pass < 2; pass++) {
		if (pass == 1)
			sim_sheet_begin(frames, scale);
		sim_reset(g, map);
		// About six 240 px screens a row, more of the narrower classes
		if (pass == 1)
			sim_sheet_cols(1440 / gfx_width() > 0 ? 1440 / gfx_width() : 1);
		int n = 0;
		if (pass == 1 && !strip_add(n, "start", scale))
			fails++;
		n++;
		snprintf(buf, sizeof buf, "%s", script);
		char *save = NULL;
		for (char *t = strtok_r(buf, " \t\n", &save); t != NULL; t = strtok_r(NULL, " \t\n", &save)) {
			int before = sim_presses();
			snprintf(tok, sizeof tok, "%s", t);
			if (!sim_run(tok, err, sizeof err)) {
				if (pass == 1)
					printf("FAIL %s\n", err);
				ok = false;
				break;
			}
			if (sim_presses() == before && strncmp(t, "shot:", 5) != 0)
				continue;
			if (pass == 1 && !strip_add(n, t, scale))
				fails++;
			n++;
		}
		frames = n;
	}
	printf("presses %d\n", sim_presses());
	if (!sim_sheet_save(path) || fails) {
		fprintf(stderr, "can't write %s\n", path);
		return 2;
	}
	return ok ? 0 : 1;
}

// --- the specimen sheet ---

// Every color token: text tokens are drawn in their color on the ground they go on (on), ground tokens filled with the
// text that goes on them (ink). Names as in ui_colors_t
static const struct { const char *name; const color_t *c, *on, *ink; const char *sample; } spec_tokens[] = {
	{ "bg", &ui_col.bg, NULL, &ui_col.fg, "Q1ABC Joe" },
	{ "fg", &ui_col.fg, &ui_col.bg, NULL, "Q1ABC Joe" },
	{ "dim", &ui_col.dim, &ui_col.hint_bg, NULL, "OK Menu" },
	{ "line", &ui_col.line, &ui_col.bg, NULL, "Disabled" },
	{ "tx", &ui_col.tx, NULL, &ui_col.pill_fg, "TX" },
	{ "rx", &ui_col.rx, NULL, &ui_col.pill_fg, "RX" },
	{ "warn", &ui_col.warn, &ui_col.bg, NULL, "SCAN" },
	{ "idle", &ui_col.idle, NULL, &ui_col.idle_fg, "IDLE" },
	{ "pill_fg", &ui_col.pill_fg, &ui_col.tx, NULL, "TX" },
	{ "pill_dark_fg", &ui_col.pill_dark_fg, &ui_col.strip_bg, NULL, "DMR 84%" },
	{ "focus", &ui_col.focus, NULL, &ui_col.focus_fg, "Channels" },
	{ "hint_bg", &ui_col.hint_bg, NULL, &ui_col.dim, "OK Menu" },
	{ "priv", &ui_col.priv, &ui_col.bg, NULL, "Priv" },
	{ "idle_fg", &ui_col.idle_fg, &ui_col.idle, NULL, "IDLE" },
	{ "focus_fg", &ui_col.focus_fg, &ui_col.focus, NULL, "Channels" },
	{ "chnum", &ui_col.chnum, &ui_col.bg, NULL, "3" },
	{ "strip_bg", &ui_col.strip_bg, NULL, &ui_col.pill_dark_fg, "DMR 84%" },
	{ "strip_warn", &ui_col.strip_warn, &ui_col.strip_bg, NULL, "SCAN" },
};
#define SPEC_TOKENS	(sizeof spec_tokens / sizeof spec_tokens[0])
#define SPEC_SAMPLE	"Q1ABC Joe TG 3100 147.060"
#define SPEC_BLOCKS	4	// blocks a frame: a 16-color panel's palette holds all they draw
#define SPEC_GAP	4

// A token's value as the RGB565 code keeps it, low bits zero and full scale 255: the values ui_theme_set is written in
static void token_rgb(color_t c, unsigned rgb[3])
{
	unsigned r = (c >> 11) & 31, gr = (c >> 5) & 63, b = c & 31;
	rgb[0] = r == 31 ? 255 : r << 3;
	rgb[1] = gr == 63 ? 255 : gr << 2;
	rgb[2] = b == 31 ? 255 : b << 3;
}

// Frames drawn on the panel itself, so the fonts and the palette are the radio's; each full frame is a sheet cell
static struct {
	bool draw;		// the second pass: frames go to the sheet (the first only counts them)
	int cells, fails, y, blocks;
	const char *label;
} spec;

static void spec_flush(void)
{
	if (spec.blocks == 0)
		return;
	if (spec.draw && !sim_sheet_add(spec.label))
		spec.fails++;
	spec.cells++;
	spec.blocks = 0;
}

// The y for a block h px high: on the frame being drawn if it has room, else on a new one
static int spec_place(int h, const char *label)
{
	if (spec.blocks > 0 && (spec.y + h > gfx_height() || spec.blocks == SPEC_BLOCKS || strcmp(label, spec.label) != 0))
		spec_flush();
	if (spec.blocks == 0) {
		gfx_clip_off();
		gfx_clear(ui_col.bg);
		spec.y = SPEC_GAP;
		spec.label = label;
	}
	int y = spec.y;
	spec.y += h + SPEC_GAP;
	spec.blocks++;
	return y;
}

static void spec_text(const font_t *f, int x, int y, const char *s, color_t c)
{
	char fit[64];
	gfx_text_fit(f, s, gfx_width() - x - 2, fit, sizeof fit);
	gfx_text(f, x, y, fit, c);
}

// A token's swatch: its sample in a box, its name and value, and the sample's contrast (its text on its ground)
// indoors and in daylight
static void spec_swatch(size_t i)
{
	const ui_layout_t *L = &ui_layout;
	int m = 2, w = gfx_width(), box_h = L->medium->h + 4;
	int y = spec_place(box_h + 2 * L->small->h, "colors");
	color_t ground = spec_tokens[i].on != NULL ? *spec_tokens[i].on : *spec_tokens[i].c;
	color_t ink = spec_tokens[i].on != NULL ? *spec_tokens[i].c : *spec_tokens[i].ink;
	gfx_fill(m, y, w - 2 * m, box_h, ground);
	gfx_rect(m, y, w - 2 * m, box_h, ui_col.line);
	spec_text(L->medium, m + 4, y + 2, spec_tokens[i].sample, ink);
	unsigned rgb[3];
	char line[64];
	token_rgb(*spec_tokens[i].c, rgb);
	snprintf(line, sizeof line, "%s %02X%02X%02X", spec_tokens[i].name, rgb[0], rgb[1], rgb[2]);
	spec_text(L->small, m, y + box_h, line, ui_col.fg);
	double li = luminance(ink, false), lg = luminance(ground, false);
	snprintf(line, sizeof line, "in %.1f:1 day %.1f:1", contrast(li, lg, 0.05), contrast(li, lg, READ_GLARE));
	spec_text(L->small, m, y + box_h + L->small->h, line, ui_col.fg);
}

// A type role: its name and cell size, then the sample in it, wrapped at words
static void spec_role(const char *name, const font_t *f)
{
	const ui_layout_t *L = &ui_layout;
	int m = 2, per = (gfx_width() - 2 * m) / f->w;
	char lines[4][32], head[64];
	int n = 0;
	const char *p = SPEC_SAMPLE;
	while (*p && n < 4) {
		int len = (int)strlen(p);
		if (len > per) {
			len = per;
			while (len > 0 && p[len] != ' ')
				len--;
			if (len == 0)
				len = per;
		}
		snprintf(lines[n++], sizeof lines[0], "%.*s", len, p);
		p += len;
		while (*p == ' ')
			p++;
	}
	int y = spec_place(L->small->h + n * f->h, "type");
	snprintf(head, sizeof head, "%s %dx%d", name, f->w, f->h);
	spec_text(L->small, m, y, head, ui_col.dim);
	for (int k = 0; k < n; k++)
		gfx_text(f, m, y + L->small->h + k * f->h, lines[k], ui_col.fg);
}

// One display class in one theme: the swatches (color panels), the type roles, then Home with every status mark
// (the layout check's w_status_marks), filled strip and plain. Returns the cells
static int spec_cells(const sim_geom_t *g, int th, bool draw)
{
	char script[1024], err[256];
	memset(&spec, 0, sizeof spec);
	spec.draw = draw;
	snprintf(script, sizeof script, "theme:%s", sim_themes[th]);
	sim_reset(g, SIM_MAP_K);
	if (!sim_run(script, err, sizeof err)) {
		printf("FAIL %s %s: %s\n", g->name, sim_themes[th], err);
		spec.fails++;
	}
	if (g->bpp != 1)	// ink or paper on a 1 bpp panel: no swatches to show
		for (size_t i = 0; i < SPEC_TOKENS; i++)
			spec_swatch(i);
	const ui_layout_t *L = &ui_layout;
	// Each type role, with the regions drawn in it (visual-language.md 4): "medium/strip/hint"
	const char *roles[] = { "tiny", "small", "medium", "large" };
	const font_t *fonts[] = { L->tiny, L->small, L->medium, L->large };
	for (int r = 0; r < 4; r++) {
		char name[48];
		snprintf(name, sizeof name, "%s%s%s%s", roles[r], L->strip_f == fonts[r] ? "/strip" : "",
			 L->hint_f == fonts[r] ? "/hint" : "", L->talk_f == fonts[r] ? "/talk" : "");
		spec_role(name, fonts[r]);
	}
	spec_flush();
	const char *marks = NULL;
	for (size_t i = 0; i < sizeof worst_screens / sizeof worst_screens[0]; i++)
		if (strcmp(worst_screens[i].name, "w_status_marks") == 0)
			marks = worst_screens[i].script;
	for (int plain = 0; plain < 2 && marks != NULL; plain++) {
		if (plain && g->bpp == 1)
			break;		// the same strip there
		snprintf(script, sizeof script, "theme:%s%s %s", sim_themes[th], plain ? " strip:off" : "", marks);
		sim_reset(g, SIM_MAP_K);
		sim_worst(true);
		if (!sim_run(script, err, sizeof err)) {
			printf("FAIL %s %s status marks: %s\n", g->name, sim_themes[th], err);
			spec.fails++;
			continue;
		}
		if (draw && !sim_sheet_add(plain ? "marks, plain strip" : "status marks"))
			spec.fails++;
		spec.cells++;
	}
	return spec.cells;
}

// uiSim --specimen: the tokens and type of every display class and theme as sheets, and the token values per theme as
// the Markdown table of docs/ux/visual-language.md 2
static int run_specimen(const char *dir, const char *geom, int theme)
{
	char path[512];
	unsigned vals[SIM_THEME_COUNT][SPEC_TOKENS][3];
	bool have[SIM_THEME_COUNT] = { false };
	int fails = 0, sheets = 0;
	const sim_geom_t *only = NULL;
	if (geom != NULL && (only = sim_geom_find(geom)) == NULL) {
		fprintf(stderr, "unknown geometry %s\n", geom);
		return 2;
	}
	mkdir(dir, 0755);
	for (int gi = 0; gi < (only != NULL ? 1 : sim_geom_count); gi++) {
		const sim_geom_t *g = only != NULL ? only : &sim_geoms[gi];
		bool mono = g->bpp == 1;
		for (int th = 0; th < (mono ? 1 : SIM_THEME_COUNT); th++) {
			if (!mono && theme >= 0 && th != theme)
				continue;
			int n = spec_cells(g, th, false);
			sim_sheet_begin(n, 2);
			spec_cells(g, th, true);
			fails += spec.fails;
			snprintf(path, sizeof path, "%s/%s_%s.png", dir, g->name, mono ? "mono" : sim_themes[th]);
			if (!sim_sheet_save(path)) {
				printf("FAIL can't write %s\n", path);
				fails++;
			}
			sheets++;
			if (!mono && !have[th]) {	// the values are the same at every color class
				sim_reset(g, SIM_MAP_K);
				char script[64], err[256];
				snprintf(script, sizeof script, "theme:%s", sim_themes[th]);
				if (sim_run(script, err, sizeof err)) {
					for (size_t i = 0; i < SPEC_TOKENS; i++)
						token_rgb(*spec_tokens[i].c, vals[th][i]);
					have[th] = true;
				}
			}
		}
	}
	// The table: themes as columns, named as Settings > Display names them in English
	static const char *const titles[SIM_THEME_COUNT] = { "Dark", "Light", "High contrast", "Night" };
	bool any = false;
	for (int th = 0; th < SIM_THEME_COUNT; th++)
		any |= have[th];
	if (any) {
		printf("| Token |");
		for (int th = 0; th < SIM_THEME_COUNT; th++)
			if (have[th])
				printf(" %s |", titles[th]);
		printf("\n|---|");
		for (int th = 0; th < SIM_THEME_COUNT; th++)
			if (have[th])
				printf("---|");
		printf("\n");
		for (size_t i = 0; i < SPEC_TOKENS; i++) {
			printf("| `%s` |", spec_tokens[i].name);
			for (int th = 0; th < SIM_THEME_COUNT; th++)
				if (have[th])
					printf(" %u,%u,%u |", vals[th][i][0], vals[th][i][1], vals[th][i][2]);
			printf("\n");
		}
	}
	printf("# specimen: %d sheets in %s\n", sheets, dir);
	return fails != 0;
}

// A number for an option: false when it isn't one or is below min (or not above it, when open)
static bool opt_number(const char *v, double min, bool open, double *out)
{
	char *end;
	double d = v != NULL ? strtod(v, &end) : 0;
	if (v == NULL || end == v || *end != 0 || !isfinite(d) || d < min || (open && d == min))
		return false;
	*out = d;
	return true;
}

// uiSim --texts: the final frame's texts as JSON lines (control characters, quotes and backslashes escaped; UTF-8 as is)
static void print_texts(void)
{
	static sim_text_t t[READ_TEXTS];
	int n = sim_live_texts(t, READ_TEXTS);
	for (int i = 0; i < n; i++) {
		printf("{\"x0\":%d,\"y0\":%d,\"x1\":%d,\"y1\":%d,\"text\":\"", t[i].x0, t[i].y0, t[i].x1, t[i].y1);
		const unsigned char *p = (const unsigned char *)t[i].s, *end = p + sizeof t[i].s;
		for (; p < end && *p; p++) {
			if (*p == '"' || *p == '\\')
				printf("\\%c", *p);
			else if (*p < 0x20)
				printf("\\u%04x", *p);
			else
				putchar(*p);
		}
		printf("\"}\n");
	}
}

int main(int argc, char **argv)
{
	const sim_geom_t *g = &sim_geoms[0];
	sim_map_t map = SIM_MAP_K;
	const char *script = "", *out = NULL, *strip = NULL;
	int scale = 2;
	bool texts = false;
	// The options that may come anywhere go first, out of argv, so the modes below see their own arguments only
	read_opts_t ro = { NULL, -1, 0, READ_DISTANCE, -1, false };
	int kept = 1;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *v = i + 1 < argc ? argv[i + 1] : NULL;
		bool bad = false;
		if (strcmp(a, "--glare") == 0)
			bad = !opt_number(v, 0, false, &ro.glare);
		else if (strcmp(a, "--pitch") == 0)
			bad = !opt_number(v, 0, true, &ro.pitch);
		else if (strcmp(a, "--distance") == 0)
			bad = !opt_number(v, 0, true, &ro.distance);
		else if (strcmp(a, "--theme") == 0)
			bad = v == NULL || (ro.theme = sim_theme_find(v)) < 0;
		else if (strcmp(a, "--all") == 0)
			ro.all = true;
		else {
			argv[kept++] = argv[i];
			continue;
		}
		if (bad) {
			fprintf(stderr, "%s takes %s\n", a, strcmp(a, "--theme") == 0 ? "dark, light, high_contrast or night" :
				strcmp(a, "--glare") == 0 ? "a number, 0 or more" : "a number above 0");
			return 2;
		}
		if (strcmp(a, "--all") != 0)
			i++;
	}
	argc = kept;
	set_glare(ro.glare);
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *v = i + 1 < argc ? argv[i + 1] : NULL;
		if (strcmp(a, "--readability") == 0) {
			ro.geom = v;
			if (ro.glare < 0)
				ro.glare = READ_GLARE;
			return run_readability(&ro);
		}
		if (strcmp(a, "--specimen") == 0 && v != NULL)
			return run_specimen(v, i + 2 < argc ? argv[i + 2] : NULL, ro.theme);
		if (strcmp(a, "--gallery") == 0 && v != NULL)
			return run_gallery(v);
		if (strcmp(a, "--sheets") == 0 && v != NULL)
			return run_sheets(v, i + 2 < argc ? argv[i + 2] : NULL);
		if (strcmp(a, "--ellipsis") == 0)
			return run_audit(v);
		if (strcmp(a, "--layout") == 0)
			return run_layout(v);
		if (strcmp(a, "--geom") == 0 && v != NULL) {
			g = sim_geom_find(v);
			if (g == NULL) {
				fprintf(stderr, "unknown geometry %s\n", v);
				return 2;
			}
			i++;
		} else if (strcmp(a, "--map") == 0 && v != NULL) {
			const char *maps = "KMVFP";
			const char *p = strchr(maps, v[0]);
			if (p == NULL || v[0] == 0) {
				fprintf(stderr, "key map is one of K M V F P\n");
				return 2;
			}
			map = (sim_map_t)(p - maps);
			i++;
		} else if (strcmp(a, "--script") == 0 && v != NULL) {
			script = v;
			i++;
		} else if (strcmp(a, "--out") == 0 && v != NULL) {
			out = v;
			i++;
		} else if (strcmp(a, "--strip") == 0 && v != NULL) {
			strip = v;
			i++;
		} else if (strcmp(a, "--scale") == 0 && v != NULL) {
			scale = atoi(v);
			i++;
		} else if (strcmp(a, "--texts") == 0) {
			texts = true;
		} else {
			fprintf(stderr, "usage: uiSim [--geom G] [--map K|M|V|F] [--script S] [--out F.png] [--scale N] "
				"[--texts] | --gallery DIR | --sheets DIR [GEOM] | --ellipsis [GEOM] | --layout [GEOM] | "
				"--readability [GEOM] "
				"[--pitch MM] [--distance MM] [--theme T] [--all] | --strip F.png [--geom G] [--map M] [--script S] "
				"[--scale N] | --specimen DIR [GEOM] [--theme T]; any of them [--glare G]\n");
			return 2;
		}
	}
	if (strip != NULL)
		return run_strip(strip, g, map, script, scale);
	char err[256];
	sim_reset(g, map);
	bool ok = sim_run(script, err, sizeof err);
	if (!ok)
		printf("FAIL %s\n", err);
	printf("presses %d\n", sim_presses());
	if (texts)
		print_texts();
	if (out != NULL && !sim_save_png(out, scale)) {
		fprintf(stderr, "can't write %s\n", out);
		return 2;
	}
	return ok ? 0 : 1;
}
