// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Weak stand-ins for everything in ui_svc.h that another package owns. Each reports "not available", except the
// settings store, which keeps values in RAM so the Settings screens work before storage-cps lands. A package that
// owns one of these defines it without the weak attribute and the linker takes that one.
#include <stddef.h>
#include <string.h>
#include "ui_svc.h"
#include "ui_svc_aprs.h"
#include "settings/settings.h"

#define WEAK __attribute__((weak))

#if CONFIG_DMR
WEAK bool ui_svc_caller_text(uint32_t id, char *out, size_t len)
{
	(void)id; (void)out; (void)len;
	return false;
}
#endif

// What each package provides, ORed; a package defines its own ui_svc_feat_* when it connects its calls
WEAK uint32_t ui_svc_feat_voice(void) { return 0; }
WEAK void ui_svc_boot_text(char line1[17], char line2[17]) { line1[0] = line2[0] = '\0'; }
WEAK void ui_svc_name_get(uint8_t which, char out[17]) { (void)which; out[0] = '\0'; }
WEAK bool ui_svc_name_set(uint8_t which, const char *text) { (void)which; (void)text; return false; }
WEAK uint32_t ui_svc_feat_data(void) { return 0; }
WEAK uint32_t ui_svc_feat_storage(void) { return 0; }
WEAK uint32_t ui_svc_feat_radio(void) { return 0; }
WEAK uint32_t ui_svc_feat_ext(void) { return 0; }
WEAK uint32_t ui_svc_features(void)
{
	return ui_svc_feat_voice() | ui_svc_feat_data() | ui_svc_feat_storage() | ui_svc_feat_radio() |
		ui_svc_feat_ext();
}

WEAK bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life) { (void)id; (void)private_call; (void)life; return false; }
#if CONFIG_BENCH_DIAG && CONFIG_P25 && CONFIG_UI_SETTINGS
WEAK void ui_svc_p25_pattern(uint8_t id) { (void)id; }
#endif
WEAK void ui_svc_focus_target(uint32_t id, bool private_call) { (void)id; (void)private_call; }

WEAK bool ui_svc_dmr_timeslot(uint8_t ts) { (void)ts; return false; }
WEAK bool ui_svc_dmr_color_code(uint8_t cc) { (void)cc; return false; }
WEAK bool ui_svc_vfo_sfr(uint8_t a) { (void)a; return false; }
WEAK bool ui_svc_mode(uint8_t mode) { (void)mode; return false; }
WEAK uint8_t ui_svc_vfo_copy(const radio_view_t *v) { (void)v; return VFO_COPY_NO_VFO; }
WEAK bool ui_svc_hear_all(bool on) { (void)on; return false; }
WEAK bool ui_svc_privacy(bool on) { (void)on; return false; }
WEAK bool ui_svc_monitor(bool on) { (void)on; return false; }
WEAK bool ui_svc_vox(bool on) { (void)on; return false; }
WEAK bool ui_svc_save_channel(void) { return false; }
WEAK void ui_svc_next_aes_key(channel_t *ch) { (void)ch; }
WEAK bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from) { (void)number; (void)ch; (void)from; return false; }
#if CONFIG_YSF
WEAK void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak)
{
	out[0] = '\0';
	if (weak)
		*weak = true;
}
WEAK void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1]) { out[0] = '\0'; }
WEAK bool ui_svc_ysf_set(uint8_t tx, uint8_t rx, bool vw, uint16_t chan) { (void)tx; (void)rx; (void)vw; (void)chan; return false; }
WEAK bool ui_svc_ysf_vw_can(void) { return true; }
#if CONFIG_YSF_GM
WEAK uint8_t ui_svc_ysf_peer_count(void) { return 0; }
WEAK bool ui_svc_ysf_peer(uint8_t i, radio_ysf_peer_t *out) { (void)i; (void)out; return false; }
WEAK bool ui_svc_ysf_peer_find(const char *call, radio_ysf_peer_t *out) { (void)call; (void)out; return false; }
WEAK bool ui_svc_ysf_peer_range(const radio_ysf_peer_t *p, uint32_t *dist_m, uint16_t *bearing) { (void)p; (void)dist_m; (void)bearing; return false; }
WEAK bool ui_svc_ysf_send_sms(const char *dst_rid, const char *dst_call, const char *text)
{ (void)dst_rid; (void)dst_call; (void)text; return false; }
#endif
#endif
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF
WEAK bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv)
{
	(void)conv;
	return ui_svc_write_channel(number, ch, from);
}
#endif
#if CONFIG_CONTACT_EDIT
WEAK bool ui_svc_write_contact(uint16_t index, const contact_t *c) { (void)index; (void)c; return false; }
#endif
WEAK bool ui_svc_zone_edit(const zone_op_t *op) { (void)op; return false; }
WEAK void ui_svc_zone_poll(void) { }
WEAK bool ui_svc_zone_pending(void) { return false; }
WEAK bool ui_svc_save_talk_target(uint32_t id, bool private_call) { (void)id; (void)private_call; return false; }

WEAK bool ui_svc_scan(bool on) { (void)on; return false; }
WEAK bool ui_svc_roam(uint8_t cmd) { (void)cmd; return false; }
#if CONFIG_DMR_TRUNK
WEAK int ui_svc_t3_channel(uint16_t num, const channel_t *ch, bool *usable) { (void)num; (void)ch; (void)usable; return -1; }
WEAK bool ui_svc_t3_name(uint8_t n, char *name) { (void)n; name[0] = '\0'; return false; }
WEAK void ui_svc_t3_cancel(void) {}
WEAK void ui_svc_t3_end(void) {}
WEAK void ui_svc_t3_reject(void) {}
WEAK void ui_svc_t3_poll(uint32_t id) { (void)id; }
WEAK void ui_svc_t3_dial(const char *digits) { (void)digits; }
WEAK bool ui_svc_t3_cli(uint32_t gw, bool ring, char *out, size_t len) { (void)gw; (void)ring; (void)out; (void)len; return false; }
#endif
WEAK bool ui_svc_scan_skip(void) { return false; }
#if CONFIG_FOTA
WEAK uint8_t ui_svc_fota(uint8_t *pct, uint32_t *step) { *pct = 0; *step = 0; return UI_FOTA_NONE; }
#endif
WEAK bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel) { (void)ref; (void)sel; return false; }
WEAK void ui_svc_selected_view(const radio_view_t *v) { (void)v; }
WEAK bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel) { (void)ref; (void)sel; return false; }
WEAK bool ui_svc_vfo_get(uint8_t index, channel_t *out) { (void)index; (void)out; return false; }
WEAK uint8_t ui_svc_receivers(void) { return 1; }
WEAK bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out)
{
	(void)v;
	(void)pane;
	(void)out;
	return false;
}
WEAK void ui_svc_beep(uint8_t beep) { (void)beep; }
WEAK void ui_svc_vibrate(uint8_t vibe) { (void)vibe; }
WEAK void ui_svc_ptt_block(bool blocked) { (void)blocked; }
WEAK void ui_svc_dtmf_block(bool blocked) { (void)blocked; }
WEAK void ui_svc_volume_hold(bool hold) { (void)hold; }
WEAK void ui_svc_aprs_msg_poll(void) { }
WEAK void ui_svc_ysf_msg_poll(void) { }
WEAK bool ui_svc_aprs_view(aprs_view_t *v) { memset(v, 0, sizeof(*v)); return false; }
WEAK void ui_svc_poll(void)
{
#if CONFIG_APRS_RX
	ui_svc_aprs_msg_poll();
#endif
#if CONFIG_YSF_GM
	ui_svc_ysf_msg_poll();
#endif
}
WEAK void ui_svc_keys_poll(void) { }
// Without key assignment no home key sends ACT_HOME_KEY_n: every action is the key map's
WEAK uint8_t ui_svc_home_key(uint8_t action, uint8_t gesture, bool home) { (void)gesture; (void)home; return action; }
WEAK bool ui_svc_key_offered(uint8_t id, int32_t value) { (void)id; (void)value; return false; }
WEAK void ui_svc_apply(uint8_t id, int32_t value) { (void)id; (void)value; }

WEAK uint16_t ui_svc_msg_count(void) { return 0; }
WEAK uint16_t ui_svc_msg_unread(void) { return 0; }
WEAK uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out) { (void)i; (void)out; return 0; }
WEAK int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read)
{ (void)id; (void)out; (void)mark_read; return -1; }
WEAK bool ui_svc_msg_delete(uint16_t id) { (void)id; return false; }
WEAK bool ui_svc_msg_send(uint32_t dst, bool group, const char *text) { (void)dst; (void)group; (void)text; return false; }
WEAK bool ui_svc_msg_reply(uint16_t id, const char *text) { (void)id; (void)text; return false; }
WEAK bool ui_svc_radio_check(uint32_t id) { (void)id; return false; }
WEAK bool ui_svc_call_alert(uint32_t id) { (void)id; return false; }
WEAK uint8_t ui_svc_ars_state(void) { return UI_ARS_OFF; }

WEAK bool ui_svc_position(ui_position_t *out) { (void)out; return false; }
#if CONFIG_GPS && CONFIG_POSITION && CONFIG_SATELLITE_TLE
WEAK bool ui_svc_position_save_gps(void) { return false; }
#endif
#if CONFIG_SATELLITE_TLE
WEAK uint8_t ui_svc_satellite_count(void) { return 0; }
WEAK bool ui_svc_satellite_get(uint8_t index, satellite_record_t *record)
{
	(void)index;
	(void)record;
	return false;
}
WEAK bool ui_svc_satellite_summary(uint8_t index, satellite_record_brief_t *summary)
{
	(void)index;
	(void)summary;
	return false;
}
WEAK bool ui_svc_satellite_tle_age(uint32_t epoch, uint16_t *age_days)
{
	(void)epoch;
	(void)age_days;
	return false;
}
WEAK uint32_t ui_svc_satellite_generation(void) { return 0u; }
WEAK uint8_t ui_svc_satellite_selected(void) { return SETTINGS_UNSET8; }
WEAK bool ui_svc_satellite_select(uint8_t index) { (void)index; return false; }
WEAK bool ui_svc_satellite_track(bool enabled, uint8_t index) { (void)enabled; (void)index; return false; }
WEAK void ui_svc_satellite_arm(void) { }
WEAK bool ui_svc_satellite_scan(bool enabled) { (void)enabled; return false; }
WEAK void ui_svc_satellite_poll(void) { }
WEAK void ui_svc_satellite_scan_state(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes)
{
	if (status != NULL) *status = RADIO_SAT_SCAN_UNAVAILABLE;
	if (completed != NULL) *completed = 0u;
	if (total != NULL) *total = 0u;
	if (passes != NULL) *passes = 0u;
}
WEAK bool ui_svc_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass)
{
	(void)rank;
	if (pass != NULL) *pass = (radio_satellite_pass_t){0};
	return false;
}

WEAK bool ui_svc_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary)
{
	(void)record_index;
	if (summary != NULL) *summary = (satellite_record_brief_t){0};
	return false;
}

WEAK bool ui_svc_satellite_oldest_tle_epoch(uint32_t *epoch)
{
	(void)epoch;
	return false;
}

WEAK bool ui_svc_satellite_view(radio_satellite_view_t *view)
{
	if (view != NULL) *view = (radio_satellite_view_t){0};
	return false;
}

WEAK bool ui_svc_satellite_path(satellite_path_view_t *path)
{
	if (path != NULL)
		*path = (satellite_path_view_t){0};
	return false;
}
WEAK bool ui_svc_satellite_replace(uint8_t index, const satellite_tle_lines_t *lines)
{
	(void)index;
	(void)lines;
	return false;
}
WEAK bool ui_svc_satellite_update_busy(void) { return false; }
#endif
WEAK uint8_t ui_svc_gps_power(void) { return UI_GPS_POWER_NONE; }
WEAK bool ui_svc_gps_sat(uint8_t i, ui_gps_sat_t *out) { (void)i; (void)out; return false; }
WEAK bool ui_svc_emergency(bool on) { (void)on; return false; }
WEAK void ui_svc_emergency_dismiss(void) { }
WEAK bool ui_svc_emergency_active(void) { return false; }
WEAK bool ui_svc_factory_reset(void) { return false; }
WEAK bool ui_svc_codeplug_answer(uint8_t answer) { (void)answer; return false; }

WEAK bool ui_svc_crash_get(ui_crash_t *out) { (void)out; return false; }
WEAK void ui_svc_crash_seen(void) { }
WEAK void ui_svc_crash_clear(void) { }
WEAK bool ui_svc_crash_send(void) { return false; }
WEAK uint8_t ui_svc_crash_tx_state(void) { return UI_CRASH_TX_IDLE; }
WEAK uint8_t ui_svc_zone_send(uint16_t zone, uint16_t pos, bool one, uint32_t dst, bool group, uint8_t *total)
{
	(void)zone; (void)pos; (void)one; (void)dst; (void)group;
	if (total != NULL)
		*total = 0;
	return 0;
}
WEAK bool ui_svc_zone_offer(ui_zone_offer_t *out) { (void)out; return false; }
WEAK void ui_svc_zone_offer_open(uint32_t serial) { (void)serial; }
WEAK bool ui_svc_zone_offer_pending(void) { return false; }
WEAK bool ui_svc_zone_offer_channel(uint32_t serial, uint16_t i, ui_zone_offer_ch_t *out) { (void)serial; (void)i; (void)out; return false; }
WEAK void ui_svc_zone_offer_reject(uint32_t serial) { (void)serial; }
WEAK bool ui_svc_zone_offer_import(uint32_t serial, uint16_t zone) { (void)serial; (void)zone; return false; }

// Safe defaults (P7): no auto-transmit feature on, tones on, hints on
static int32_t settings[UI_SET_RAM_COUNT] = {
	[UI_SET_KEY_TONES] = 1, [UI_SET_TONE_VOLUME] = 5, [UI_SET_TALK_PERMIT] = 1, [UI_SET_MESSAGE_TONE] = 1,
	[UI_SET_BRIGHTNESS] = 100, [UI_SET_BACKLIGHT_S] = 30, [UI_SET_HINTS] = 1,
	[UI_SET_REPLY_S] = 10, [UI_SET_TOT_S] = 180, [UI_SET_SQUELCH] = 5, [UI_SET_MIC_GAIN] = 5, [UI_SET_ALIAS_SHOW] = 1,
	[UI_SET_PTT_LOCKED] = 1, [UI_SET_LOW_BATTERY] = 15, [UI_SET_LONG_PRESS_MS] = 600, [UI_SET_REPEAT_MS] = 120,
	[UI_SET_ROAM_SURVEY] = 1, [UI_SET_ROAM_BEACON_S] = 60, [UI_SET_ROAM_BEACON_LEN] = 4, [UI_SET_TFTP_WRITE] = 1,
	[UI_SET_MSG_FORMAT] = 255,	// Automatic
	[UI_SET_VIBRATE] = 1, [UI_SET_VOLUME] = RADIO_VOLUME_DEFAULT, [UI_SET_DUAL_DELAY_MS] = RADIO_DUAL_DELAY_MS,
	[UI_SET_BCAST_STEP] = 200,
	[UI_SET_NOISE_REDUCTION] = 1,
};
// (ui_svc_storage.c keeps the ones settings_t has fields for: these are the defaults of the rest, and the UI's
// stand-ins in a build without the store)

int32_t ui_svc_ram_get(uint8_t id) { return id < UI_SET_RAM_COUNT ? settings[id] : 0; }

bool ui_svc_ram_set(uint8_t id, int32_t value)
{
	if (id >= UI_SET_RAM_COUNT)
		return false;	// past the table (RAM is short): the codeplug's, set through ui_svc_storage.c
	settings[id] = value;
	return true;
}

static bool ysf_gm_beacon_stub;
WEAK int32_t ui_svc_setting_get(uint8_t id)
{
	if (id == UI_SET_YSF_GM_BEACON)
		return ysf_gm_beacon_stub ? 1 : 0;
	return ui_svc_ram_get(id);
}
WEAK bool ui_svc_setting_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_YSF_GM_BEACON) {
		ysf_gm_beacon_stub = value != 0;
		return true;
	}
	return ui_svc_ram_set(id, value);
}
