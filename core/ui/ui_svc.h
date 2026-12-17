// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the UI needs from packages it doesn't own, as thin calls. ui_svc_stub.c defines every one weakly with a
// harmless "not in this build" behavior, so the UI builds and runs alone; the owning package defines the real one
// (a strong definition replaces the weak one at link time). docs/spec/ui.md lists who owns what.
//
// All calls come from the UI task and must not block for long (queue a request and return).
#ifndef UI_SVC_H
#define UI_SVC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "i18n.h"
#include "radio/radio.h"
#include "codeplug/zone_edit.h"
#if CONFIG_SATELLITE_TLE
#include "satellite/store.h"
#endif
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#endif
#if CONFIG_NXDN
#include "nxdn/nxdn_codeplug.h"
#endif
#if CONFIG_YSF
#include "ysf/ysf_codeplug.h"
#endif

// The UI services' one radio view copy (the UI task's only; too big for its stack). A service fetches it with
// radio_get_view and reads it before returning: nothing may hold it across a call into another service
extern radio_view_t ui_svc_view;

// --- What is available (screens gray out what isn't, and say why on SELECT) ---
#define UI_FEAT_TALK_TARGET	(1u << 0)	// ui_svc_talk_to / ui_svc_focus_target (dmr-voice)
#define UI_FEAT_TIMESLOT	(1u << 1)	// ui_svc_dmr_timeslot (dmr-voice / radio core)
#define UI_FEAT_COLOR_CODE	(1u << 2)	// ui_svc_dmr_color_code
#define UI_FEAT_MODE		(1u << 3)	// ui_svc_mode: FM <-> DMR on a channel
#define UI_FEAT_HEAR_ALL	(1u << 4)	// ui_svc_hear_all latch
#define UI_FEAT_PRIVACY		(1u << 5)	// ui_svc_privacy
#define UI_FEAT_SCAN		(1u << 6)	// ui_svc_scan (radio-features)
#define UI_FEAT_VOX		(1u << 7)
#define UI_FEAT_SMS		(1u << 8)	// ui_svc_msg_* (dmr-data)
#define UI_FEAT_SIGNALING	(1u << 9)	// ui_svc_radio_check / ui_svc_call_alert (dmr-data)
#define UI_FEAT_SAVE_CHANNEL	(1u << 10)	// ui_svc_save_channel (storage-cps)
#define UI_FEAT_GPS		(1u << 11)	// ui_svc_position
#define UI_FEAT_EMERGENCY	(1u << 12)	// ui_svc_emergency
#define UI_FEAT_MONITOR_LATCH	(1u << 13)	// ui_svc_monitor latch (FM)
#define UI_FEAT_FACTORY_RESET	(1u << 14)	// ui_svc_factory_reset (storage-cps)
#define UI_FEAT_ROAMING		(1u << 15)	// ui_svc_roam (DMR repeater roaming, the radio core)
#define UI_FEAT_VIBRATE		(1u << 16)	// ui_svc_vibrate: CONFIG_VIBRATE and hal_power_t.vibrate
#define UI_FEAT_VOLUME		(1u << 17)	// the volume is the radio's to set: no knob (radio_volume_soft), VOL key + Settings
#define UI_FEAT_BCAST		(1u << 18)	// a broadcast FM receiver (radio_bcast_capable): its VFO step setting
#define UI_FEAT_ZONE_SHARE	(1u << 19)	// ui_svc_zone_* (zone sharing over DMR data, CONFIG_ZONE_SHARE)
#define UI_FEAT_VOLUME_KNOB	(1u << 21)	// the level follows a knob (radio_volume_follows_knob): Settings > Key lock > Knob when locked
#define UI_FEAT_REF_TRIM	(1u << 20)	// a reference trim (hal_radio_t.ref_trim, radio/ref_trim.h): Freq trim setting
#define UI_FEAT_P25		(1u << 22)	// P25 on this board (CONFIG_P25, radio_p25_fits): the VFO's mode tile offers it
#define UI_FEAT_NXDN		(1u << 23)	// NXDN on this board (CONFIG_NXDN, radio_nxdn_fits): the same
#define UI_FEAT_SPEAKER_SELECT	(1u << 24)	// a speaker besides the radio's own (speaker_out_available): its Sound row
#define UI_FEAT_YSF		(1u << 25)	// YSF on this board (CONFIG_YSF, radio_ysf_fits): the same
uint32_t ui_svc_features(void);
// The parts of it each package reports (ui_svc_features ORs them): dmr-voice / radio core, dmr-data, storage-cps,
// radio-features
uint32_t ui_svc_feat_voice(void);
uint32_t ui_svc_feat_data(void);
uint32_t ui_svc_feat_storage(void);
uint32_t ui_svc_feat_radio(void);
// A package outside the four above that connects calls of its own (dmr-ext: UI_FEAT_EMERGENCY with its
// ui_svc_emergency); weak 0 until one does
uint32_t ui_svc_feat_ext(void);

// --- Talk target (dmr-voice; information-architecture.md 1, three lifetimes) ---
typedef enum {
	UI_TALK_TEMPORARY,	// until the channel changes or BACK on Home
	UI_TALK_PERMANENT,	// written to the channel (the codeplug)
	UI_TALK_DEFAULT,	// back to the channel's default (clears a temporary target)
} ui_talk_life_t;
bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life);
// The target focused in a list now (0 = none): a PTT press while it is focused transmits to it once (one-shot) and
// keeps it for the reply window. The radio reads this at PTT down; the UI calls it on every focus change
void ui_svc_focus_target(uint32_t id, bool private_call);

// --- On-the-fly channel changes (temporary, P7) ---
bool ui_svc_dmr_timeslot(uint8_t ts);
bool ui_svc_dmr_color_code(uint8_t cc);
// The VFO's SFR role (CONFIG_SFR, sfr.md 4): a as a channel's SFR byte A; false: not in this build
bool ui_svc_vfo_sfr(uint8_t a);
bool ui_svc_mode(uint8_t mode);			// radio_mode_t: the VFO's mode (a channel's goes through Copy to VFO)
// A channel mode's name as the screens show it (radio_mode_t). A name, never translated
static inline const char *ui_mode_name(uint8_t mode)
{
	return mode == RADIO_MODE_DMR ? "DMR" : mode == RADIO_MODE_P25 ? "P25" : mode == RADIO_MODE_NXDN ? "NXDN" :
	       mode == RADIO_MODE_YSF ? "YSF" : "FM";
}
// Copy to VFO: the channel on view into the VFO, which opens (CONFIG_VFO). Returns a radio_vfo_copy_t: VFO_COPY_OK
// when the request went to the radio core, else why nothing changed
uint8_t ui_svc_vfo_copy(const radio_view_t *v);
bool ui_svc_hear_all(bool on);
bool ui_svc_privacy(bool on);			// false also when there is no key: the UI says how to add one
// The key check value of privacy key slot 1 (docs/spec/key-check.md), six hex digits; false when the slot has no key
bool ui_svc_privacy_kcv(char out[7]);
// The stored keys (codeplug/key_store.h: privacy slots, then traffic keys) for Settings > Privacy > Keys: how many, and
// entry i with its check value, never the key
struct key_entry_s;
uint16_t ui_svc_keys_count(void);
bool ui_svc_key(uint16_t i, struct key_entry_s *e);
#if CONFIG_KEY_FILL
// Key fill between radios (ui_svc_keyfill.c, docs/spec/key-fill.md): one session while the Key fill screen is open.
// What the screen shows
typedef struct {
	uint8_t state;		// kf_state_t (keyfill/keyfill.h); KF_ST_IDLE while the randomness pool fills
	uint8_t role;		// 0 sender, 1 receiver
	uint8_t why;		// KF_WHY_*: why it failed
	uint8_t result;		// the DONE result (KF_STORED or a KF_RES_*)
	bool by_peer;		// the failure came as the other radio's ABORT
	bool kcv_ok;		// kcv holds the stored key's check value
	uint8_t kcv[3];
	uint8_t presses;	// random key presses the pool still wants (0: full)
	uint32_t own_id, peer_id;
	uint32_t code;		// the six-digit code, from Compare on
} ui_kf_view_t;
enum { UI_KF_OK, UI_KF_NO_ID, UI_KF_BAD_PEER, UI_KF_BUSY };
// Start a session: receive (key < 0), or send stored key `key` (ui_svc_key's index) to dst. own: this radio's DMR ID
// on the air; low: every transmission at the lowest power until the session ends (a direct mode channel, key-fill.md
// 2.1). UI_KF_*
uint8_t ui_svc_kf_start(int32_t key, uint32_t own, uint32_t dst, bool low);
bool ui_svc_kf_view(ui_kf_view_t *out);		// false: no session
void ui_svc_kf_confirm(bool same);		// the user's answer in Compare
// The screen is left: ABORT to the other radio when there is one, then the session is wiped and freed
void ui_svc_kf_end(void);
// Every UI pass: runs the session (and the end of one left); true when what the screen shows may have changed
bool ui_svc_kf_tick(const radio_view_t *v, uint32_t now);
#endif
#if CONFIG_GROUP_KEY_FILL
// Group key fill (ui_svc_groupkey.c, docs/spec/group-key-fill.md): one session while the Group key screen is open.
// What the screen shows
typedef struct {
	uint8_t state;		// UI_GK_*
	uint8_t why;		// UI_GK_WHY_*: why it failed
	bool send;		// the sender's session
	uint8_t copies;		// sender: copies on air so far
	uint8_t presses;	// sender: random key presses the pool still wants
	uint32_t left_s;	// receiver: seconds the window stays open
	uint32_t sender;	// receiver: who sent the key shown
	uint32_t tg;		// sender: the talkgroup
	uint8_t key_id;		// the key ID sent
	uint8_t save_id;	// receiver: the key ID it will be saved as
	bool kcv_ok;
	uint8_t kcv[3];
} ui_gk_view_t;
enum { UI_GK_RANDOM, UI_GK_SENDING, UI_GK_SENT, UI_GK_LISTEN, UI_GK_GOT, UI_GK_SAVING, UI_GK_SAVED, UI_GK_FAILED };
enum { UI_GK_WHY_NONE, UI_GK_WHY_CHANNEL, UI_GK_WHY_TARGET, UI_GK_WHY_NO_ID, UI_GK_WHY_KEY, UI_GK_WHY_BUSY,
       UI_GK_WHY_SEND, UI_GK_WHY_TIMEOUT, UI_GK_WHY_STORE };
// Start a session on the channel in v: receive (key < 0), or send stored key `key` (ui_svc_key's index, an AES-256
// traffic key) to the channel's talkgroup. UI_GK_WHY_NONE, or why not
uint8_t ui_svc_gk_start(int32_t key, const radio_view_t *v);
bool ui_svc_gk_view(ui_gk_view_t *out);		// false: no session
void ui_svc_gk_save_id(uint8_t id);		// the key ID the user typed for the key shown
void ui_svc_gk_save(void);			// OK on the key shown: stored by a storage job
void ui_svc_gk_drop(void);			// Back on the key shown: dropped, the window listens on
void ui_svc_gk_end(void);			// the screen is left: wiped and freed by the next tick
bool ui_svc_gk_tick(const radio_view_t *v, uint32_t now);
void ui_svc_gk_zeroize(void);			// the emergency wipe's RAM step (zeroize_ram_hook)
#endif
bool ui_svc_monitor(bool on);			// FM monitor latch
bool ui_svc_vox(bool on);
// Make temporary channel changes permanent (storage-cps): false when busy, off a stored channel, or unavailable
bool ui_svc_save_channel(void);
// Store a whole channel (the channel editor, ui.md 2.1) at number 1..CODEPLUG_CHANNELS_MAX, as a storage job like
// ui_svc_save_channel. from: the stored channel ch is a copy of (number itself when edited in place), 0 = none; a
// copy of a channel of a kind takes its mode with it (channel-modes.md 2.4). false: a write is still going on, or no
// codeplug storage in this build
void ui_svc_next_aes_key(channel_t *ch);
bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from);
#if CONFIG_YSF
// This radio's YSF radio ID (radio_ysf_rid): five characters, made from the MCU's unique ID. weak (may be
// NULL): it comes from the fallback, so it may not be unique (docs/spec/ysf.md 6)
void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak);
// The callsign YSF sends: the codeplug's YSF record; "" = none (PTT refused)
void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1]);
// Set the DG-IDs (0-99; receive 0 hears every one) and whether we send VW (else DN): in the VFO (chan 0) they stay;
// on stored channel chan they last until another channel is taken (radio_ysf_settings_t.temp_chan). False: out of range
bool ui_svc_ysf_set(uint8_t tx, uint8_t rx, bool vw, uint16_t chan);
// The board sends VW (radio_ysf_vw_can); without it the view says DN whatever is set
bool ui_svc_ysf_vw_can(void);
// Rooms (docs/spec/ysf.md 9): send a command (radio_req_ysf_wx; false: not on a YSF channel), the node's state, a
// room of the page held
bool ui_svc_ysf_wx(uint8_t cmd, uint32_t arg, const char *text);
void ui_svc_ysf_wx_state(radio_ysf_wx_t *out);
bool ui_svc_ysf_wx_room(uint8_t i, ysf_wx_room_t *out);
#endif
#if CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF
// A P25, NXDN or YSF channel's own settings, its tag's parameter block (p25-codeplug.md 2, nxdn-codeplug.md 2,
// ysf-codeplug.md 2)
typedef union {
#if CONFIG_P25
	p25_conv_t p25;
#endif
#if CONFIG_NXDN
	nxdn_conv_t nxdn;
#endif
#if CONFIG_YSF
	ysf_chan_t ysf;
#endif
} ui_air_conv_t;
// ui_svc_write_channel for a P25, NXDN or YSF channel (ch's kind, or a plain one in that mode) with conv as its block: the
// channel editor's NAC, RAN and rate. A plain channel takes its talk target and talkaround from the radio's settings
// as it does without conv
bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv);
#endif
#if CONFIG_CONTACT_EDIT
// Store a contact (the contact editor, ui.md 2.4) at index 1..CODEPLUG_CONTACTS_MAX, as a storage job. false: a write
// is still going on, or no codeplug storage in this build
bool ui_svc_write_contact(uint16_t index, const contact_t *c);
#endif
// The zone editor (ui.md 2.2): op is queued and runs as a storage job (zone_edit_apply), in order; the radio follows
// zone indexes it moves. A refusal in the job raises UI_EV_SAVE_FAILED and drops what was queued after it. false:
// the queue is full, or no codeplug storage in this build. ui_svc_zone_poll (every UI tick) starts the job when
// another write held it back; ui_svc_zone_pending: changes not yet written
bool ui_svc_zone_edit(const zone_op_t *op);
void ui_svc_zone_poll(void);
bool ui_svc_zone_pending(void);
// Write the talk target into the channel (UI_TALK_PERMANENT): false if it isn't a stored contact or can't be written
bool ui_svc_save_talk_target(uint32_t id, bool private_call);

// --- Scan (radio-features). Whether a scan runs is radio_view_t.scan ---
bool ui_svc_scan(bool on);			// on: the zone (in the VFO: the band); off: stop where it is
bool ui_svc_scan_skip(void);			// nuisance delete of the channel that stopped the scan
// Dual watch (docs/ux/dual-watch.md): two channels, each a channel of any zone or the VFO. ref[sel] is the selected
// one: PTT transmits on it (and the watch goes on after), keys and quick settings act on it. NULL refs stop the
// watch on the selected one. False: the radio can't watch this pair (today's radio core: two channels of one zone)
typedef struct {
	bool vfo;
	uint16_t zone, pos;	// a channel: zone index and position in it; a VFO: pos is which, 0 or 1
} ui_dual_ref_t;
bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel);
// The radio's dual watch now: the pair and the selected one. False: it isn't watching
bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel);
// How many channels the radio hears at once: 1 = dual watch alternates between them (no radio in the tree has more)
uint8_t ui_svc_receivers(void);
// On a radio with a receiver per dual watch channel (ui_svc_receivers() > 1): what pane's receiver hears. Both can
// receive at once; the audio is one of them (heard). False: no receiver of its own (one receiver alternates). v is
// the radio's view the UI task holds (radio_get_view, not the dual watch mix): the selected pane's call is read from it
typedef struct {
	bool active;		// a call or a signal now
	bool heard;		// its audio is the one playing
	bool dmr;
	bool group;
	int16_t rssi_dbm;
	uint32_t src, dst;
	char src_name[24];
	bool ysf;		// src_name is a YSF callsign
	uint8_t ysf_sub;	// ... what the call is (RADIO_YSF_SUB_*)
	bool gps_range;
	uint32_t gps_dist_m;
	uint16_t gps_bearing;
} ui_dual_rx_t;
bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out);
// VFO `index`'s settings (0 or 1) while something else is on view (a dual watch pane). False: not known
bool ui_svc_vfo_get(uint8_t index, channel_t *out);

// --- DMR repeater roaming (the radio core, docs/spec/dmr-roaming.md). Its state is radio_view_t.roam ---
bool ui_svc_roam(uint8_t cmd);			// radio_roam_cmd_t: zone on / off, roam now, lock / unlock

#if CONFIG_DMR_TRUNK
// --- Trunked channels (docs/spec/dmr-trunking-codeplug.md 4). The system in use is radio_view_t.t3 ---
// The system of channel num, read as ch (-1: not a trunked channel; 0xFF: it names none); *usable (may be NULL): the
// system is set up
int ui_svc_t3_channel(uint16_t num, const channel_t *ch, bool *usable);
bool ui_svc_t3_name(uint8_t n, char *name);	// system n's name (CODEPLUG_NAME_LEN + 1); false: no such system
void ui_svc_t3_cancel(void);
void ui_svc_t3_reject(void);
void ui_svc_t3_poll(uint32_t id);	// poll an MS for its short data (radio_req_t3_poll)
// CONFIG_DMR_TRUNK_GW (else no-ops): the digits ("0-9*#", up to 16) the next call through a dialing gateway sends,
// and whether src is a dialing gateway on the system in use (false: no, or not this build); out: the caller's number
// it gave for its call being followed now, "" when it gave none
void ui_svc_t3_dial(const char *digits);
bool ui_svc_t3_cli(uint32_t gw, char *out, size_t len);
#endif

// --- Beeps (radio-features): the radio sounds key beeps only when its key_beep setting is on ---
typedef enum { UI_BEEP_KEY, UI_BEEP_ERROR, UI_BEEP_MESSAGE, UI_BEEP_BATTERY_LOW, UI_BEEP_CALL_ALERT } ui_beep_t;
void ui_svc_beep(uint8_t beep);
// --- Vibration (radio-features 4.1): a pattern on the board's motor; the UI asks only when Settings > Sound >
// Vibrate is on. Weak no-op without CONFIG_VIBRATE ---
typedef enum { UI_VIBE_MESSAGE, UI_VIBE_CALL, UI_VIBE_EMERGENCY } ui_vibe_t;
void ui_svc_vibrate(uint8_t vibe);
// PTT while the keys are locked (Settings > Key lock > PTT when locked): blocked = the input layer doesn't hand PTT
// presses to the radio core (a PTT already held is still released). Weak no-op without the input layer
void ui_svc_ptt_block(bool blocked);
// Keys locked: DTMF keys send nothing during FM TX (radio-features.md 3.7). Weak no-op without the input layer
void ui_svc_dtmf_block(bool blocked);
// Keys locked with Settings > Key lock > Knob when locked Off: the radio holds its level and ignores the volume knob; false
// follows the knob again. Weak no-op without the radio core
void ui_svc_volume_hold(bool hold);

// --- Messages and signaling (dmr-data) ---
#define UI_MSG_TEXT_MAX	143
typedef struct {
	uint32_t src;		// sender (or, for sent ones, recipient)
	bool group;		// sent to a talkgroup
	bool unread;
	bool sent;		// one we sent
	uint32_t age_ms;	// how long ago
	char name[17];		// sender's name if known
	char text[UI_MSG_TEXT_MAX + 1];
} ui_msg_t;
uint16_t ui_svc_msg_count(void);		// inbox, newest first
uint16_t ui_svc_msg_unread(void);
uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out);	// inbox ID, or zero; out may be NULL
int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read);	// current index or -1
bool ui_svc_msg_delete(uint16_t id);
// Queue a text message; the result comes back as a ui_notify() event
bool ui_svc_msg_send(uint32_t dst, bool group, const char *text);
bool ui_svc_msg_reply(uint16_t id, const char *text);
bool ui_svc_radio_check(uint32_t id);
bool ui_svc_call_alert(uint32_t id);
// ARS registration with the presence server (Settings > Connections > Data services), as dmrArsState_t
enum { UI_ARS_OFF, UI_ARS_REGISTERING, UI_ARS_REGISTERED, UI_ARS_REFUSED, UI_ARS_NO_ANSWER };
uint8_t ui_svc_ars_state(void);

// --- Location ---
typedef struct {
	bool fix;
	uint8_t sats;		// used in the fix
	int32_t lat_e7, lon_e7;	// degrees x 1e7
	int16_t alt_m;
	bool alt_ok;
	uint8_t mode;		// 1 no fix, 2 2D, 3 3D, 0 unknown (CONFIG_GPS_SKY)
	uint8_t in_view;	// satellites the receiver reports: ui_svc_gps_sat 0 .. in_view - 1
	uint16_t hdop10;	// horizontal dilution x 10, 0xFFFF unknown
	uint16_t speed_kmh, course;	// 0xFFFF unknown
	uint32_t utc_hms;	// hhmmss, 0xFFFFFFFF unknown
} ui_position_t;
bool ui_svc_position(ui_position_t *out);	// false: no GPS on this radio (or off)
#if CONFIG_GPS && CONFIG_POSITION && CONFIG_SATELLITE_TLE
bool ui_svc_position_save_gps(void);	// save the current fresh board fix as the fixed-position fallback
#endif
#if CONFIG_SATELLITE_TLE
uint8_t ui_svc_satellite_count(void);
bool ui_svc_satellite_get(uint8_t index, satellite_record_t *record);
bool ui_svc_satellite_summary(uint8_t index, satellite_record_brief_t *summary);
uint32_t ui_svc_satellite_generation(void);
bool ui_svc_satellite_tle_age(uint32_t epoch, uint16_t *age_days);
uint8_t ui_svc_satellite_selected(void);
bool ui_svc_satellite_select(uint8_t index);
bool ui_svc_satellite_track(bool enabled, uint8_t index);
void ui_svc_satellite_arm(void);
bool ui_svc_satellite_scan(bool enabled);
void ui_svc_satellite_poll(void);
void ui_svc_satellite_scan_state(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes);
bool ui_svc_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass);
bool ui_svc_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary);
bool ui_svc_satellite_oldest_tle_epoch(uint32_t *epoch);
bool ui_svc_satellite_view(radio_satellite_view_t *view);
bool ui_svc_satellite_path(satellite_path_view_t *path);
bool ui_svc_satellite_replace(uint8_t index, const satellite_tle_lines_t *lines);
bool ui_svc_satellite_update_busy(void);
#endif
// The radio's GPS for the status strip: none, or one with Settings > Location > GPS off or on, however it was set
enum { UI_GPS_POWER_NONE, UI_GPS_POWER_OFF, UI_GPS_POWER_ON };
uint8_t ui_svc_gps_power(void);
// One satellite for the GPS screen's sky plot and signal bars
enum { UI_GNSS_GPS, UI_GNSS_GLONASS, UI_GNSS_GALILEO, UI_GNSS_BEIDOU, UI_GNSS_QZSS, UI_GNSS_COUNT };
typedef struct {
	uint8_t sys;		// UI_GNSS_*
	uint8_t num;		// its number within the system
	uint8_t elev;		// degrees 0-90, 0xFF unknown
	uint8_t snr;		// dB-Hz, 0 not tracked
	uint16_t az;		// degrees, 0xFFFF unknown
	bool used;		// in the fix
} ui_gps_sat_t;
bool ui_svc_gps_sat(uint8_t i, ui_gps_sat_t *out);	// false past the last

// --- Emergency, reset ---
// Emergency is dmr-ext's: it defines ui_svc_emergency and reports UI_FEAT_EMERGENCY from ui_svc_feat_ext. Until
// then the weak stub says "not set up"
bool ui_svc_emergency(bool on);
// Our own emergency is going (alarm, hot mic or in emergency until canceled): the key then cancels it
bool ui_svc_emergency_active(void);
// dmr-ext: a new emergency alert heard becomes UI_EV_EMERGENCY (ok: an alarm, else a call); run from ui_svc_poll
void ui_svc_emergency_poll(void);
// Every UI pass: fire UI_EV_APRS_MESSAGE when a new message addressed to us arrives (CONFIG_APRS_RX; weak no-op without it)
void ui_svc_aprs_msg_poll(void);
// The emergency screen was acknowledged: the received alert is dismissed (weak no-op without dmr-ext)
void ui_svc_emergency_dismiss(void);
// The settings back to their defaults and the native codeplug area emptied (never the open-firmware codeplug or the
// calibration: those would need a second, explicit confirmation), then the radio restarts. Done by the housekeeping
// task, not the UI's; false if it can't be started (no flash, or a save still going on)
bool ui_svc_factory_reset(void);
// Another firmware's codeplug (codeplug_foreign, docs/spec/codeplug-native.md 2): the codeplug write the UI asks for
// is held, not made, and UI_EV_CODEPLUG_FOREIGN asks the owner. The answer: UI_CP_CANCEL drops the write; UI_CP_NEW
// clears the old codeplug, starts a new one and makes the write; UI_CP_USE keeps the old codeplug as the radio's own,
// erasing nothing, and drops the write (it was made on the built-in channels shown until then). Storage jobs. false:
// nothing held, or a write still going on
enum { UI_CP_CANCEL, UI_CP_NEW, UI_CP_USE };
bool ui_svc_codeplug_answer(uint8_t answer);

// --- The crash log (CONFIG_CRASH_LOG) and its report (CONFIG_CRASH_REPORT; ui_svc_crash.c, docs/spec/crash-log.md) ---
typedef struct {
	bool seen;		// shown or answered before (no prompt after the restart)
	bool sent;		// the report went out
	uint8_t count;		// crashes in a row nobody looked at
	uint32_t uptime_ms;	// how long the radio had run
	uint32_t build;		// the commit's first 8 hex digits (0 unknown)
	char summary[48];	// "Fault 3 at 0802C4A9 in radio"
} ui_crash_t;
// What happens after a crash (UI_SET_CRASH_MODE)
enum { UI_CRASH_SEND_OFF, UI_CRASH_SEND_ASK, UI_CRASH_SEND_AUTO };
// The report's progress (the DMR data service's request states)
enum { UI_CRASH_TX_IDLE, UI_CRASH_TX_QUEUED, UI_CRASH_TX_SENDING, UI_CRASH_TX_OK, UI_CRASH_TX_FAILED };
// The record kept from before this start; false when there is none
bool ui_svc_crash_get(ui_crash_t *out);
// Shown or answered: no prompt for it after the next restart, and the next crash counts from 1 again
void ui_svc_crash_seen(void);
// Forget it
void ui_svc_crash_clear(void);
// Send the report to the target contact (UI_SET_CRASH_CONTACT) on the current channel. False: no record, no target
// (or the contact is gone), or one is still going
bool ui_svc_crash_send(void);
// UI_CRASH_TX_*: the last report's progress; OK also marks the record sent
uint8_t ui_svc_crash_tx_state(void);

// --- Zone sharing (CONFIG_ZONE_SHARE; ui_svc_zone.c, docs/spec/zone-share.md). Weak stubs say "not in this build" ---
// Send zone `zone`, or only its channel at position `pos` when one is true, to a contact or talkgroup on the channel
// in use. The channels that went (a zone may not fit whole; 0: nothing went: a send still going, no DMR channel, or
// it can't be read); *total, when not NULL, the zone's channels. The end comes as UI_EV_ZONE_SENT. With zone
// UI_ZONE_NONE and one, pos is a channel's number instead (the channel editor's Share channel to...)
#define UI_ZONE_NONE	0xFFFFu
uint8_t ui_svc_zone_send(uint16_t zone, uint16_t pos, bool one, uint32_t dst, bool group, uint8_t *total);
typedef struct {
	bool channel;		// one channel, not a zone
	uint32_t serial;	// which offer: the calls below act on this one only
	uint32_t src;		// the sender's DMR ID
	uint8_t channels;	// in the record
	uint8_t in_band;	// of them, the ones this radio can receive (the rest are left out)
	uint8_t unavailable;	// of those, channels on a system the radio doesn't have: they come in unavailable
	char name[17];		// the zone's (or channel's) name as sent
	char from[17];		// the sender's contact name, "" when not a contact
} ui_zone_offer_t;
// The offer waiting for the user (false: none). Opening it stops it from expiring
bool ui_svc_zone_offer(ui_zone_offer_t *out);
void ui_svc_zone_offer_open(uint32_t serial);
// Cheap, for every UI pass: an offer still waits (the banner about it stays while it does)
bool ui_svc_zone_offer_pending(void);
// Row i of the preview: name, receive frequency, DMR or FM, whether the radio can receive it
typedef struct {
	char name[17];
	uint32_t rx_hz;
	bool dmr;
	bool in_band;
	bool unavailable;	// on a system the radio doesn't have
} ui_zone_offer_ch_t;
bool ui_svc_zone_offer_channel(uint32_t serial, uint16_t i, ui_zone_offer_ch_t *out);
void ui_svc_zone_offer_reject(uint32_t serial);
// Import it (a storage job): a zone record becomes a zone, or updates the one an earlier send made; a channel record
// joins zone `zone`. False: a codeplug write is still going on. The end comes as UI_EV_ZONE_IMPORTED
bool ui_svc_zone_offer_import(uint32_t serial, uint16_t zone);

// UI_SET_DUAL_B: 0 none, a codeplug channel number 1..CODEPLUG_CHANNELS_MAX, or a VFO (UI_DUAL_B_VFO + 0 or 1); with
// UI_DUAL_ON when the watch runs (it comes back at power on), and UI_DUAL_B_SEL when B is selected: the code is then
// A's, the channel the radio isn't on at power on (settings_t.dual_b, dual_state)
#define UI_DUAL_B_VFO	(CODEPLUG_CHANNELS_MAX + 1)
#define UI_DUAL_B_VFO2	(UI_DUAL_B_VFO + 1)
#define UI_DUAL_CODE	0xFFFF
#define UI_DUAL_ON	0x10000
#define UI_DUAL_B_SEL	0x20000

#define UI_KEY_ROLES	9	// KEYASSIGN_ROLES (core/input/keyassign.h)

// --- Settings persistence (storage-cps). The stub keeps them in RAM (lost at power off) ---
typedef enum {
	UI_SET_KEY_TONES, UI_SET_TONE_VOLUME, UI_SET_TALK_PERMIT, UI_SET_VOICE_PROMPTS, UI_SET_MESSAGE_TONE,
	UI_SET_BRIGHTNESS, UI_SET_BACKLIGHT_S, UI_SET_THEME, UI_SET_LARGE_TEXT, UI_SET_HINTS,
	UI_SET_REPLY_S, UI_SET_TOT_S, UI_SET_SQUELCH, UI_SET_MIC_GAIN, UI_SET_HEAR_ALL_DEFAULT, UI_SET_ALIAS_SHOW,
	UI_SET_AUTO_LOCK_S, UI_SET_PTT_LOCKED,
	UI_SET_GPS, UI_SET_POS_FORMAT, UI_SET_POS_SEND_S, UI_SET_POS_REPLY,
	UI_SET_HOTSPOT_AUTO, UI_SET_CHECK_REPLY, UI_SET_ALERT_ANSWER,
	UI_SET_BATTERY_SAVER, UI_SET_AUTO_OFF_MIN, UI_SET_LOW_BATTERY,
	UI_SET_LONG_PRESS_MS, UI_SET_REPEAT_MS, UI_SET_UPDOWN_HOME,
	UI_SET_PRIVACY_TYPE, UI_SET_PRIVACY_KEY,	// key slot 1 (settings-store.md 3.1): dmrPrivacyType_t, key value
	// DMR roaming (Tools > Roaming, dmr-roaming.md 6.2): survey 0 off / 1 synced / 2 per site, the repeaters' beacon
	// interval s (0 none) and duration s, the wake probe 0 / 1
	UI_SET_ROAM_SURVEY, UI_SET_ROAM_BEACON_S, UI_SET_ROAM_BEACON_LEN, UI_SET_ROAM_PROBE,
	UI_SET_TFTP_WRITE,	// codeplug writes over TFTP allowed (CONFIG_TFTP; settings_t.net_flags)
	// Text messages (dmr-data.md 5): the format ours go in, dmr_sms_format_t (2 ETSI IP text, 1 ETSI short data, 0
	// Motorola TMS)
	UI_SET_MSG_FORMAT,
	// USB network (usb-network.md 1, 5): the network personality at power-on, control station passthrough (the PC
	// answers the radio's data), the fixed link pair (192.168.10.x) instead of the address by DMR ID
	UI_SET_USB_BOOT_NET, UI_SET_PC_ENDPOINT, UI_SET_USB_FIXED_LINK,
	// Reassignable keys (Settings > Keys, CONFIG_KEY_ASSIGN; core/input/keyassign.h): a KEYFN_* each, kept in the
	// codeplug's quick-key slots. Press and long press of board.side_keys[0], then [1], ...: UI_SET_KEY_FIRST + 2 *
	// role (+ 1 for the long press), UI_KEY_ROLES roles
	UI_SET_KEY_FIRST, UI_SET_KEY_LAST = UI_SET_KEY_FIRST + 2 * UI_KEY_ROLES - 1,
	UI_SET_VIBRATE,		// vibrate for alerts (Settings > Sound, CONFIG_VIBRATE; settings_t.ui_flags)
	UI_SET_ACCENT,		// the highlight color, UI_ACCENT_* (Settings > Display; settings_t.accent bits 0-2)
	UI_SET_STRIP,		// the status strip filled with it (Settings > Display; settings_t.accent bit 3)
	// The crash report (Settings > Advanced > Crash log, CONFIG_CRASH_REPORT; settings_crash_mode / settings_crash_contact):
	// after a crash UI_CRASH_SEND_*, the target's codeplug contact number (1-based, 0 none)
	UI_SET_CRASH_MODE, UI_SET_CRASH_CONTACT,
	UI_SET_VOLUME,		// speaker volume 0 (mute) .. RADIO_VOLUME_MAX of a radio without a knob (UI_FEAT_VOLUME; settings_t.volume)
	// Dual watch (CONFIG_DUAL_WATCH, docs/ux/dual-watch.md): after a call on the other channel, PTT talks there for a
	// while (settings_t.ui_flags); the last B, UI_DUAL_B_* (settings_dual_b)
	UI_SET_DUAL_TALK_BACK, UI_SET_DUAL_B,
	// The VFO's step (Settings > Talk, CONFIG_VFO; settings_t.vfo_step_hz) in 10 Hz units, 833 the 8.33 kHz air band
	// grid; 0 auto: the width's, 12.5 or 25 kHz
	UI_SET_VFO_STEP,
	// Dual watch on one receiver: the wait after a signal, ms (Settings > Talk; radio_settings_t.dual_delay_ms)
	UI_SET_DUAL_DELAY_MS,
	UI_SET_NOISE_REDUCTION,	// the vocoder's mic noise reduction on DMR TX (Settings > Talk & listen; accent bits 6-7)
	UI_SET_MIC_AGC,		// the vocoder's mic AGC on DMR TX (accent bits 6-7); while on, mic gain is step 5 and dimmed
	UI_SET_SFR_RX,		// what an SFR user channel hears, dmr_sfr_rx_t (Settings > Talk, CONFIG_SFR; radio_settings_t.sfr_rx)
	UI_SET_SFR_CWID,	// the SFR repeater's CW ID interval code 0..4 (Settings > Talk, CONFIG_SFR; radio_settings_t.sfr_cwid)
	// The VFO's step in the broadcast band, whatever the VFO step (Settings > Talk, CONFIG_BCAST_FM;
	// radio_settings_t.bcast_step) in kHz: 200 (the odd tenths) or 100
	UI_SET_BCAST_STEP,
	UI_SET_ZONE_OFFERS,	// accept zone shares from other radios: 1 on (the default), 0 off (settings_t.zs_offers)
	UI_SET_DMR_ID,		// the radio's own DMR ID in the codeplug, 1..CODEPLUG_DMR_ID_MAX (a set is a codeplug write job)
	UI_SET_REF_TRIM,	// reference oscillator trim, ppb -10000..+10000 (Settings > Advanced; settings_t.ref_trim_ppb)
	UI_SET_LANGUAGE,	// the UI's language, i18n.h lang_value: "en" English, 0 never picked (Settings > Display; settings_t.lang)
	UI_SET_RX_EXT,		// receive past the band table (Settings > Advanced; settings_t.cp_flags, CONFIG_RX_EXT)
	// Knob when locked: 1 the volume knob works while the keys are locked (the default), 0 it does nothing
	// (UI_FEAT_VOLUME_KNOB; settings_t.sound_flags bit SETTINGS_KNOB_LOCK, stored inverted)
	UI_SET_KNOB_WHEN_LOCKED,
	// The position service's settings (Settings > Location, CONFIG_POSITION; core/position/position.h): where our
	// position comes from (position_pref_t), the fixed position in 1e-7 degree (both 0 = not set), our position
	// sent in DMR voice calls 0 / 1 (ETSI GPS Info, CONFIG_DMR_GPS)
	UI_SET_POS_SOURCE, UI_SET_POS_FIXED_LAT, UI_SET_POS_FIXED_LON, UI_SET_POS_DMR_CALLS,
	// The power of channels set to the radio's (Settings > Talk; settings_t.master_power): a board power level index,
	// board.power_default when not set
	UI_SET_MASTER_POWER,
	UI_SET_RAM_COUNT,	// the ids up to here have a slot in ui_svc_ram_get/set's table; those after live elsewhere only
	// Home's talk line: the talkgroup's name first, 1 on (Settings > Display; updown_home bit 7, ui_svc_storage.c)
	UI_SET_LABEL_FIRST = UI_SET_RAM_COUNT,
	// The ARS server's and the off-net IP gateway's DMR IDs, 0 = off (Settings > Connections > Data services,
	// CONFIG_DMR_ARS / CONFIG_DMR_IP_GATEWAY): the setting in force; a set is a codeplug write job (the settings area,
	// docs/spec/codeplug-settings.md), which the radio core takes when codeplug_kv_serial() moves on
	UI_SET_ARS_SERVER,
	UI_SET_IP_GATEWAY,
	// Settings > Sound, 1 on (the default), 0 off. Tones kept as keys of the settings area over the radio core's
	// radio_settings_t.tones_off (radio_keys.h radio_tone_rows), set as above
	UI_SET_CALL_END_TONE,	// DMR: a call heard has ended
	UI_SET_TOT_WARN_TONE,	// the TX time-out is near
	UI_SET_BATTERY_TONE,	// low and critical battery
	UI_SET_TX_DENY_TONE,	// PTT refused, or a transmission cut by the time-out
	// ... and two kept where they already were: the scan stop tone (radio_settings_t.scan_beep, off by default) and
	// the emergency tone for an alert heard (dmr_emergency_settings_t.rx_tone, CONFIG_DMR_EMERGENCY)
	UI_SET_SCAN_TONE,
	UI_SET_EMERGENCY_TONE,
	// Signaling tones (Settings > Signaling tones; radio_settings_t.sig_dmr / sig_fm / sig_hz / sig_ms,
	// core/radio/sigtone.h): per event (start of a transmission, its end, a reception's end) where it sounds in DMR and
	// in FM (sig_out_t), then the event's chain of ten steps, a frequency in Hz and a length in ms (0 ends it). Each
	// group is the events in order: UI_SET_SIG_DMR + sig_event_t, UI_SET_SIG_HZ + 10 * event + step
	UI_SET_SIG_DMR, UI_SET_SIG_DMR_LAST = UI_SET_SIG_DMR + 2,
	UI_SET_SIG_FM, UI_SET_SIG_FM_LAST = UI_SET_SIG_FM + 2,
	UI_SET_SIG_HZ, UI_SET_SIG_HZ_LAST = UI_SET_SIG_HZ + 29,
	UI_SET_SIG_MS, UI_SET_SIG_MS_LAST = UI_SET_SIG_MS + 29,
	// One step of a chain, set whole (its frequency and length in one write of the settings area): the value is
	// UI_SIG_STEP(event, step, Hz, ms). Write only
	UI_SET_SIG_STEP,
	UI_SET_BLUETOOTH,	// use the Bluetooth module or ignore it, powered either way (CONFIG_BT_PTT; bt_off inverted)
	// Hand mic speaker: 1 the hand microphone's speaker plays beside the radio's own, 0 only the radio's
	// (UI_FEAT_SPEAKER_SELECT, CONFIG_SPEAKER_SELECT; settings_t.sound_flags bit SETTINGS_SOUND_HANDSET_SPK)
	UI_SET_HANDSET_SPK,
	// Our position sent in YSF DN calls 0 / 1 (Settings > Location and quick settings, CONFIG_YSF; the position
	// service's, as UI_SET_POS_DMR_CALLS)
	UI_SET_POS_YSF_CALLS,
	UI_SET_COUNT
} ui_setting_t;

// The value of UI_SET_SIG_STEP: the frequency in bits 0-11, the length in 10 ms units in 12-18, the step in 19-22, the event in 23-24
#define UI_SIG_STEP(ev, k, hz, ms)	((int32_t)(((hz) & 0xFFFu) | ((((ms) / 10u) & 0x7Fu) << 12) | (((k) & 15u) << 19) | (((ev) & 3u) << 23)))

// UI_SET_ACCENT values: the theme's own highlight (blue), or one of seven. Color displays only
enum {
	UI_ACCENT_DEFAULT, UI_ACCENT_RED, UI_ACCENT_ORANGE, UI_ACCENT_YELLOW, UI_ACCENT_TEAL, UI_ACCENT_BLUE,
	UI_ACCENT_PURPLE, UI_ACCENT_PINK, UI_ACCENT_COUNT
};
int32_t ui_svc_setting_get(uint8_t id);
bool ui_svc_setting_set(uint8_t id, int32_t value);
// The RAM table behind the stub (defaults until set): for the settings no package stores
int32_t ui_svc_ram_get(uint8_t id);
bool ui_svc_ram_set(uint8_t id, int32_t value);
// A setting has its value (at start-up for every one, then on each change): hand it to the package that acts on it
// (the radio core's radio_settings_t for time-out, key beeps, backlight, battery saver)
void ui_svc_apply(uint8_t id, int32_t value);
// The reply window value shown for the radio core's settings (ui_svc_radio.c; the codeplug's hang time when unset)
int32_t ui_svc_reply_shown(const radio_settings_t *s);

// --- Inbound: events other packages hand to the UI (any task; the UI picks them up on its next pass) ---
typedef enum {
	UI_EV_MESSAGE,		// a message arrived: index (inbox), id, name, text
	UI_EV_MESSAGE_SENT,	// ok = delivered (confirmed; index 1: sent, the format or a group has no confirmation) /
				// failed after retries (index 2: not sent, the channel's encryption has no form for text)
	UI_EV_CALL_ALERT,	// call alert received from id
	UI_EV_RADIO_CHECK,	// answer to our radio check: ok, ms
	UI_EV_PRIVATE_CALL,	// a private call to us from id started
	UI_EV_EMERGENCY,	// emergency received from id
	UI_EV_HOTSPOT_STARTED,	// the host started hotspot mode
	UI_EV_SCAN_STOPPED,	// the scan stopped on a channel
	UI_EV_CALL_ALERT_RESULT,	// our call alert: ok = the radio answered, else no answer after the retries
	UI_EV_SAVE_FAILED,	// a save to the codeplug the UI asked for failed later (why: what failed)
	UI_EV_POWER_OFF_FAILED,	// auto power off dropped the power latch but the radio is still on (the knob holds it)
	UI_EV_ZONE_OFFER,	// another radio (id, name) offers a zone or channel (index 1): text "Zone Club, 24 channels"
	UI_EV_ZONE_SENT,	// our zone to id (index 1: a talkgroup): ok = it went out whole
	UI_EV_ZONE_IMPORTED,	// the import ended: ok with name (the zone here), index (channels), id 1 for an update, ms
				// the channels of a kind that can't be used (their system isn't set up here); else why
				// says why
	UI_EV_CODEPLUG_FOREIGN,	// a codeplug write is held: ask what to do with another firmware's codeplug
	UI_EV_APRS_MESSAGE,	// an APRS message addressed to us: name = sender callsign, text = message text
} ui_event_kind_t;

typedef struct {
	uint8_t kind;		// ui_event_kind_t
	bool ok;
	uint16_t index;
	uint32_t id;
	uint32_t ms;
	char name[17];
	union {
		char text[40];
		tr_id_t why;	// UI_EV_SAVE_FAILED, UI_EV_ZONE_IMPORTED: what failed, a key (TR_NONE: none)
	};
} ui_event_t;
// The owner's two boot screen lines from the codeplug (storage-cps); empty strings when there are none
void ui_svc_boot_text(char line1[17], char line2[17]);
// The codeplug's name fields (Settings > My radio): the radio name (8 characters; APRS takes its first word as the
// callsign) and the two boot screen lines (16 each). Set is a storage job: false while another one is pending
enum { UI_NAME_RADIO, UI_NAME_BOOT1, UI_NAME_BOOT2, UI_NAME_YSF_CALL, UI_NAME_COUNT };	// YSF_CALL: CONFIG_YSF
void ui_svc_name_get(uint8_t which, char out[17]);
bool ui_svc_name_set(uint8_t which, const char *text);

// Queue an event for the UI (copies it). False when the queue is full (the event is dropped)
bool ui_notify(const ui_event_t *ev);
// Zone sharing (ui_svc_zone.c): ui_svc_data.c hands it the data service's zone events (DMR_DATA_EV_ZONE_*) to make
// into UI events; false: none
bool ui_svc_zone_event(uint8_t kind, uint32_t id, ui_event_t *ev);
// Every UI pass: a package whose state the UI polls (rather than one that calls ui_notify) turns changes into events
void ui_svc_poll(void);
// Every UI pass: the side key assignment follows a codeplug a CPS wrote, and a change made in Settings goes to the
// codeplug (CONFIG_KEY_ASSIGN)
void ui_svc_keys_poll(void);
// A home key's event (ACT_HOME_KEY_n, board.home_keys): the action it does now, its function on Home (home true) or
// the key's own action elsewhere; ACT_NONE for nothing. Any other action comes back as it is (CONFIG_KEY_ASSIGN)
uint8_t ui_svc_home_key(uint8_t action, uint8_t gesture, bool home);
// Settings > Keys: value may go in the setting id's slot (a home key's role can't hold Monitor or Tone burst)
bool ui_svc_key_offered(uint8_t id, int32_t value);
// The key map in use, with Settings > Keys applied, has an A/B key on a press or a hold (without CONFIG_KEY_ASSIGN:
// the board's key map, ui_has_action)
bool ui_svc_ab_key(void);

#endif
