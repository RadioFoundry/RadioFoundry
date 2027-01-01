// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio core: owns the channel / VFO state, squelch, PTT and the TX timer, and drives board.radio.
// It runs in its own task. The UI reads a snapshot and posts requests; it never touches the hardware.
#ifndef RADIO_CORE_H
#define RADIO_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include "codeplug/codeplug.h"
#include "config.h"
#include "hal_traits.h"
#if CONFIG_SATELLITE_TLE
#include "satellite/path.h"
#include "satellite/store.h"
typedef enum {
	RADIO_SAT_SCAN_IDLE,
	RADIO_SAT_SCAN_RUNNING,
	RADIO_SAT_SCAN_COMPLETE,
	RADIO_SAT_SCAN_UNAVAILABLE,
} radio_satellite_scan_status_t;
typedef struct {
	uint8_t record_index;
	uint16_t aos_minutes;
	uint8_t maximum_elevation_deg;
	bool visible_now;
} radio_satellite_pass_t;
typedef struct {
	bool tracking;
	uint8_t index;
	uint8_t status;
	uint32_t nominal_rx_hz, nominal_tx_hz;
	int64_t rx_offset_hz, tx_offset_hz;
} radio_satellite_tracking_view_t;
typedef struct {
	radio_satellite_tracking_view_t tracking;
	bool valid, visible_now, los_known, horizon_clipped;
	uint32_t aos_in_s, los_in_s;
	uint16_t maximum_elevation_tenths;
	int16_t elevation_tenths;
} radio_satellite_view_t;
#endif
#include "radio/radio_p25.h"
#include "radio/radio_nxdn.h"
#include "radio/radio_ysf.h"

typedef enum {
	RS_IDLE,	// receiving, squelch closed
	RS_RX,		// receiving, squelch open (carrier and tone)
	RS_TX,
	RS_TX_DENIED,	// PTT held but transmit refused (RX-only, out of band, timed out); shown until PTT release
} radio_state_t;

// TXDENY_MODE: the channel's mode is not built in (a DMR channel in an FM-only build, or the reverse).
// DMR: NO_CODEC no vocoder merged (receive only), NO_DMR the modem didn't start, BUSY a call on our slot (polite
// access), NO_REPEATER the repeater didn't wake, REJECTED the modem refused, HOTSPOT the radio is a hotspot now,
// NO_ID no DMR ID in the codeplug (REFUSED on P25 also when its engine did not start on this board), SFR_RPT the radio is the channel's single frequency repeater. BUSY on FM: busy channel lockout. INHIBIT: transmit is switched off in the
// settings. BATTERY: the battery is critical. AM: the channel is received in AM (the air band, CONFIG_AM_RX): receive
// only, the radio never transmits there. BCAST: the same for the broadcast band (CONFIG_BCAST_FM). The board refused to
// key in band: HWOPT while a hardware option still needs a person's answer (board_hwopt_pending, hal_hwopt.h),
// otherwise REFUSED. BENCH: the debug link's air interface bench holds the modem (CONFIG_AIR_RAW). TRUNK: a trunked
// channel gave no voice channel (RADIO_TRUNK_WHY_* in radio_p25_view_t.twhy or radio_t3_brief_t.why says why). AIR_NO_TX: the board's air interface receives this
// mode's profile but can't transmit it (NXDN at a rate the provider only receives). Data only (radio_view_t data_deny,
// packet_deny), never PTT: NOT_DMR the channel isn't DMR, DATA_ENCRYPTED the channel's encryption has no form for
// packet data (text, positions), so none is sent; signaling still goes
typedef enum {
	TXDENY_NONE, TXDENY_RX_ONLY, TXDENY_BAND, TXDENY_TIMEOUT, TXDENY_NO_FREQ, TXDENY_MODE,
	TXDENY_NO_CODEC, TXDENY_NO_DMR, TXDENY_BUSY, TXDENY_NO_REPEATER, TXDENY_REJECTED, TXDENY_HOTSPOT, TXDENY_NO_ID,
	TXDENY_INHIBIT, TXDENY_BATTERY, TXDENY_AM, TXDENY_BCAST, TXDENY_SFR_RPT, TXDENY_HWOPT, TXDENY_REFUSED,
	TXDENY_CEASED,	// the system stopped the over (DMR reverse channel)
	TXDENY_BENCH, TXDENY_TRUNK, TXDENY_AIR_NO_TX, TXDENY_AES_KEY,
	TXDENY_AES_WAIT,	// AES: the MI reservation is not saved yet (dmrAesSeq_t)
	TXDENY_NOT_DMR, TXDENY_DATA_ENCRYPTED,
	TXDENY_MODEM_FAULT,	// the DMR modem chip stopped answering and is being restarted
	TXDENY_MODEM_VERSION,	// air modes: the modem's software version is unsupported (board_t.modem_version_unsupported)
	TXDENY_NO_PA_CAL,	// the board refused and has no drive for this power level here (hal_radio_t.tx_drive_level 0)
	TXDENY_UNLOCKED,	// the synthesizer has no lock on this channel (radio_view_t.rx_unlocked): it would key off
				// frequency; or the receive frequency is outside the bands (rx_off_band)
	TXDENY_NO_CALLSIGN,	// YSF: no callsign set (Settings > My radio > YSF callsign)
	TXDENY_TRUNKED_SITE,	// DMR: a conventional channel on a trunked site's carrier (DMR_TX_ERR_TRUNKED)
} tx_deny_t;

// Busy channel lockout (FM): CARRIER refuses PTT while anything is heard on the channel; WRONG_TONE only while a
// carrier without our RX tone is heard (the channel is used by another group)
typedef enum { RADIO_BCL_OFF, RADIO_BCL_CARRIER, RADIO_BCL_WRONG_TONE } radio_bcl_t;
// VOX: off, on channels whose codeplug entry allows it, on every FM channel
typedef enum { RADIO_VOX_OFF, RADIO_VOX_CHANNEL, RADIO_VOX_ALL } radio_vox_t;

// The radio core's settings (docs/spec/radio-features.md). The radio core loads them from the settings store at
// start-up (docs/spec/settings-store.md 3) and saves every change made with radio_set_settings
typedef struct {
	uint16_t tot_s;		// the radio's TX time-out, for channels whose own is 0; 0 = none
	uint8_t tot_warn_s;	// warning beep this long before the time-out, 0 = none
	uint8_t bcl;		// radio_bcl_t
	bool roger_beep;	// FM: a short tone pair at the end of each transmission (CONFIG_FM_TX_TONES)
	bool tx_inhibit;	// refuse every transmission
	// Scan (CONFIG_SCAN)
	uint8_t scan_resume;	// scan_resume_t (radio/scan.h): 0 time, 1 carrier, 2 stop
	uint8_t scan_hold_s;	// time mode: move on after this long on a signal
	uint16_t scan_delay_ms;	// after the signal ends, move on after this long
	uint16_t scan_dwell_ms;	// listen time per channel with nothing heard
	bool scan_priority;	// zone scan: revisit the start channel between the others
	bool scan_beep;		// a short beep when the scan stops on a signal
	uint16_t dual_delay_ms;	// dual watch on one receiver: after a signal ends, stay on its channel this long (the
				// reply), looking at the other one in between
	// Beeps (CONFIG_BEEP)
	uint8_t beep_level;	// 0 = silent .. 100: the loudest a beep gets (it follows the volume up to this)
	bool key_beep;		// radio_req_beep(BEEP_KEY) sounds
	bool talk_permit;	// DMR: the talk permit tone when the voice goes on air (channels without no_beep)
	uint8_t tones_off;	// Settings > Sound tones off, bit n for radio_tone_rows[n] (radio_keys.h); a key of the
				// codeplug's settings area holds over it (docs/spec/codeplug-settings.md 5.2)
	// Signaling tones (sigtone.h), by sig_event_t: where each sounds in DMR and FM (sig_out_t), 0 = the radio's own
	// tone for the event (talk permit, call end, roger beep); and each event's chain of up to 10 steps, a frequency in
	// Hz (a multiple of 10) and a length in 10 ms (a step of length 0 ends it; no step = the event's standard sound).
// Only in a build with CONFIG_SIG_TONES: radio_settings_t has four static copies and copies on task stacks
#if CONFIG_SIG_TONES
	uint8_t sig_dmr[3];
	uint8_t sig_fm[3];
	uint16_t sig_hz[3][10];
	uint8_t sig_ms[3][10];
#endif
	// VOX (CONFIG_VOX)
	uint8_t vox;		// radio_vox_t
	uint8_t vox_level;	// sensitivity 1 (needs a loud voice) .. 10
	uint16_t vox_tail_ms;	// stays keyed this long after the voice stops
	// Power
	uint8_t rx_save;	// receiver battery saving (CONFIG_BATTERY_SAVE): 0 off, 1..3 = sleep 1, 2, 4 x the listen time
	uint16_t rx_save_idle_s;	// starts after this long without activity
	uint16_t battery_off_s;	// switch off after this long with the battery critical, 0 = never
	uint16_t backlight_dim_s;	// for batt_backlight_pct (radio/battery.h): dim after, 0 = never
	uint16_t backlight_off_s;	// off after, 0 = never
	// DMR (CONFIG_DMR)
	uint8_t reply_s;	// reply window after a call, 0 = off .. 30 s, RADIO_REPLY_CODEPLUG = the codeplug's hang times
	// DMR repeater roaming (CONFIG_DMR_ROAMING; docs/spec/dmr-roaming.md). Which zones roam is kept apart (RREQ_ROAM)
	int8_t roam_rssi_dbm;	// threshold: the site counts as weak below it, a candidate must reach it (-125 .. -60)
	uint8_t roam_hyst_db;	// a candidate must beat the current site by this much (1 .. 30)
	uint8_t roam_probe;	// 0 passive, 1 wake probe (a BS_Dwn_Act on each silent site visited: transmits)
	uint16_t roam_check_s;	// periodic search: look at the other sites this often, 0 = off (30 .. 3600)
	uint16_t roam_beacon_s;	// the repeaters' idle beacon interval, 0 = none (10 .. 600); must match the repeaters
	uint8_t roam_beacon_len_s;	// their beacon duration (1 .. 10)
	uint8_t roam_survey;	// 0 off, 1 the sites beacon together (one window), 2 each on its own schedule
	bool rpt_beacon;	// our repeater roles (SFR) key an idle beacon on that interval and duration
	uint8_t sfr_rx;		// SFR user channels hear: dmr_sfr_rx_t (0 the repeat only, 1 both first arrival, 2 dual-path RX)
	uint8_t sfr_cwid;	// our SFR repeater's CW ID interval: 0 off, 1 5 min, 2 10, 3 15, 4 30 (CONFIG_SFR)
	// Broadcast FM (CONFIG_BCAST_FM)
	uint8_t bcast_step;	// the VFO's automatic step there: RADIO_BCAST_STEP_200_ODD or RADIO_BCAST_STEP_100
} radio_settings_t;

// radio_settings_t.bcast_step: 200 kHz between the odd tenths (88.1, 88.3 MHz: the broadcast channels of the
// Americas), or every 100 kHz. Either way a frequency typed in may be any 100 kHz point
#define RADIO_BCAST_STEP_200_ODD	0u
#define RADIO_BCAST_STEP_100		1u

#define RADIO_REPLY_CODEPLUG	0xFFu	// radio_settings_t.reply_s: the codeplug's hang times (else the stack's 10 s)
// radio_settings_t.dual_delay_ms: the default and the most. In the wait the receiver looks at the other channel for a
// scan dwell after each dwell back on the signal's
#define RADIO_DUAL_DELAY_MS	1000u
#define RADIO_DUAL_DELAY_MAX_MS	10000u

typedef enum { RADIO_BATT_OK, RADIO_BATT_LOW, RADIO_BATT_CRITICAL } radio_batt_t;	// = batt_level_t

// DTMF (radio-features.md 3.7)
#define RADIO_DTMF_MIN_MS	100	// shortest tone: a quick tap still decodes
#define RADIO_DTMF_GAP_MS	60	// shortest pause between two digits: the same digit twice decodes as two
#define RADIO_DTMF_SHOWN	8	// digits of this transmission the view keeps (the TX screen shows them)

#if CONFIG_DMR
#define RADIO_ALIAS_MAX		31	// talker alias characters (DMR_TA_TEXT_MAX)

// What the DMR side is doing, for the screens
typedef enum {
	RDMR_IDLE,		// listening
	RDMR_RX,		// playing a call that passed the filters
	RDMR_RX_OTHER,		// a call on our slot we don't play (other talkgroup, encrypted)
	RDMR_TX_WAIT,		// PTT held: waiting for the channel or waking the repeater
	RDMR_TX,		// on air
	RDMR_TX_ENDING,		// PTT released: finishing the superframe
	RDMR_TX_DATA,		// sending data / a CSBK for the data service (SMS, ACK, call alert, ...)
	RDMR_TX_PERMIT,		// PTT held, the channel ours: the talk permit plays before keying (CAP_BEEP_NOT_ON_AIR)
} radio_dmr_state_t;

typedef struct {
	uint32_t src, dst;
	bool group;		// group call, else private
	bool to_us;		// private call to our ID
	bool encrypted;		// privacy service option or a PI header
	bool emergency;		// the emergency service option
	bool pi_header;		// a PI header was heard (an MI-based scheme: we can't decrypt it)
	char src_name[CODEPLUG_NAME_LEN + 1];	// codeplug contact, else the DMR ID database's text cut short, "" if unknown
	char dst_name[CODEPLUG_NAME_LEN + 1];	// talkgroup name, "" if unknown
	// The caller's position from an ETSI GPS Info LC (CONFIG_DMR_GPS, docs/spec/dmr-voice.md)
	bool gps_valid;
	uint8_t gps_err;	// position error code: 0 < 2 m, 1 < 20 m ... 5 <= 200 km, 6 more, 7 unknown
	int32_t gps_lat, gps_lon;	// 1e-7 degree
	bool gps_range;		// our own position is known: distance and bearing below are valid
	uint32_t gps_dist_m;
	uint16_t gps_bearing;	// degrees from north, from us to the caller
} radio_dmr_call_t;

typedef struct {
	bool active;		// the call stack runs (a DMR channel, not hotspot mode)
	bool killed;		// a Tier III kill was taken: the stack never starts until a factory reset (settings t3_kill)
	bool codec;		// the vocoder is merged: voice plays and PTT works
	uint8_t state;		// radio_dmr_state_t
	uint32_t own_id;
	uint8_t cc, ts;		// the channel's
	uint8_t rx_cc, rx_ts;	// the call heard (digital monitor: any color code, either slot); rx_ts 0 = unknown
	bool rmo;		// through a repeater
	bool repeater_up;
	// Where PTT goes now (the reply target during the reply window)
	uint32_t target_id;
	bool target_private;
	char target_name[CODEPLUG_NAME_LEN + 1];
	bool reply_active;
	uint8_t reply_s;	// reply window seconds left
	bool target_manual;	// a talk target chosen for now (contact, typed ID, call back), until the channel changes
	bool privacy;		// a privacy key is loaded: encrypted calls play, our calls go out encrypted
	bool alias_tx;		// our talker alias goes out on this channel
	bool gps_tx_channel;	// the channel's codeplug setting asks for our position in its calls (CONFIG_DMR_GPS)
	bool hear_all;		// every talkgroup on our slot: MONITOR held, or the hear all latch
	bool hear_all_latch;	// hear all latched (radio_req_dmr_hear_all), until the channel changes
	uint32_t focus_id;	// the focused row's target (radio_req_dmr_focus), 0 = none: PTT talks to it once
	// The channel's SFR role (CONFIG_SFR, docs/spec/sfr.md 4): sfrRole_t, 0 none. A repeater role runs instead of the
	// call stack (active false): sfr_rpt, with its outbound slot keyed (sfr_keyed) and an inbound call (sfr_busy)
	uint8_t sfr_role;
	uint8_t sfr_inbound;	// the role's inbound slot: 0 TS1, 1 TS2 (the outbound one is the other)
	bool sfr_rpt;
	bool sfr_keyed;
	bool sfr_busy;
	bool sfr_cw;		// the repeater role keys its CW ID now (CONFIG_SFR, sfr.md 4, CW ID)
	uint16_t sfr_cwid_sent, sfr_cwid_cut;	// its IDs keyed to the end, and cut or skipped (no callsign, retuned)
	bool focus_private;
	bool one_shot;		// PTT went to the focused target: it stays the talk target for the reply window
	// The current call (RX or TX); valid while state != RDMR_IDLE
	radio_dmr_call_t call;
	bool late_entry;
	char alias[RADIO_ALIAS_MAX + 1];	// talker alias so far (CONFIG_DMR_TALKER_ALIAS), "" if none
	int16_t rssi_dbm;	// last burst of the call, 0 = unknown
	uint32_t call_ms;	// duration of the current call
	// The last call heard
	radio_dmr_call_t last;
	uint32_t last_ms;	// hal_millis() of its last burst, 0 = none yet
	uint32_t underruns;	// TX voice frames sent as silence (diagnostics)
	bool tx_released;	// a DMR transmission whose PTT is up, running on to its superframe boundary
} radio_dmr_view_t;
#endif

#if CONFIG_DMR_ROAMING
#define RADIO_ROAM_SITES	16	// = ROAM_SITES_MAX (radio/roam.h)

// Why roaming can't start a search now (docs/spec/dmr-roaming.md 4.3)
typedef enum {
	RROAM_BLOCK_NONE, RROAM_BLOCK_MODE, RROAM_BLOCK_HOTSPOT, RROAM_BLOCK_SCAN, RROAM_BLOCK_TX, RROAM_BLOCK_CALL,
	RROAM_BLOCK_REPLY, RROAM_BLOCK_QUIET, RROAM_BLOCK_OVERRIDE, RROAM_BLOCK_EMERGENCY,
} radio_roam_block_t;

// radio_roam_view_t.state (= roam_state_t in radio/roam.h)
enum { RROAM_STATE_OFF, RROAM_STATE_WATCH, RROAM_STATE_SEARCH, RROAM_STATE_LOCKED, RROAM_STATE_SURVEY };

// Roaming for the screens: what they show, in every view copy (radio_view_t.roam)
typedef struct {
	bool zone_on;		// the current zone is a roaming zone
	uint8_t state;		// roam_state_t: 0 off (not active here), 1 watch, 2 search, 3 locked
	uint8_t why;		// roam_why_t of the running or last search (0 none, 1 weak, 2 tx_fail, 3 manual, 4 check, 5 stale)
	uint8_t pending;	// a latched trigger waiting (roam_why_t)
	uint8_t blocked;	// radio_roam_block_t now
	uint8_t sites;		// sites in the zone (0 when roaming is off here)
	uint8_t site;		// the site the radio is on (index)
	uint8_t home;		// the site the user picked
	int16_t rssi_dbm;	// the current site's average, 0 = unknown
	bool weak;		// that average is below the threshold
	uint8_t visit;		// the site a survey visit or search is on, 0xFF = none
	uint8_t win_conf;	// the shared beacon window: 0 unknown, 1 from one beacon, 2+ confirmed
	uint8_t confirm;	// a confirm visit planned to this site + 1, 0 = none
	uint32_t roams;		// moves to another site
} radio_roam_view_t;

// ... and the rest, for the debug link: radio_with_roam_detail, one copy (the view itself is copied by every task)
typedef struct {
	uint32_t searches, stays, aborts, probes, triggers;
	uint16_t site_number[RADIO_ROAM_SITES];	// codeplug channel numbers
	int16_t site_rssi[RADIO_ROAM_SITES];	// last measurement (the current site: its average), 0 = none
	// The survey (docs/spec/dmr-roaming.md 4.8 - 4.10)
	uint32_t win_next_ms;	// ms until the next window, 0 = not known
	uint32_t surveys, visits, cuts, beacons, confirms;
	int16_t site_surv[RADIO_ROAM_SITES];	// the survey's average, 0 = none / not heard
	uint16_t site_age_s[RADIO_ROAM_SITES];	// s since the survey measured it, 0xFFFF = never
	uint32_t site_phase_ms[RADIO_ROAM_SITES];	// its last beacon's start in the interval (ms), UINT32_MAX = unknown
	uint16_t site_fresh16;	// bit i: site i's survey data is fresh
} radio_roam_detail_t;
#endif

#if CONFIG_DMR_TRUNK
// A DMR Tier III trunked system (docs/spec/dmr-trunking.md 11): what the screens show, in every view copy
typedef struct {
	bool on;		// a trunked system is running
	uint8_t sys;		// the channel's codeplug system, n + 1 (0: a conventional channel, or the debug link's system)
	bool unavail;		// the channel is trunked and its system isn't set up (dmr-trunking.md 12.4)
	uint8_t fallback;	// 12.5: 0 off, 1 on the fallback channel, 2 looking for the TSCC from it
	uint32_t fallbacks, backs;	// times the radio went to the fallback channel, and came back from it
	uint8_t state;		// t3_state_t
	uint8_t reg;		// t3_reg_t
	uint16_t polls, poll_fails;	// short data polls from the menus, and those refused or unanswered
	bool ringing;		// an incoming private call awaits PTT to answer
	bool in_phone;		// following a telephone call (a gateway at either end): Back on Home ends it
	uint16_t other;		// searching: C_SYScode of another system heard (t3_ms_other), 0 none
	uint8_t other_fid;	// searching: the FID of a non-ETSI trunking system heard (t3_ms_other_fid), 0 none
	uint8_t why;		// RADIO_TRUNK_WHY_* of the last PTT refused (TXDENY_TRUNK)
	bool alerting;		// the called radio is ringing
	bool requesting;	// PTT asked for a channel and no answer has come yet
	bool refused;		// the system refused the registration (t3_ms_reg_refused)
	uint8_t fails;		// moves when a call fails after PTT was released (why says why): the UI says so
	uint16_t unmapped;	// the channel (LPCN) of the last grant no plan or row knew, 0 none
	uint32_t ring_src;	// caller ID while an incoming private call awaits PTT, or zero
} radio_t3_brief_t;

// ... and all of it, for the debug link: radio_get_t3_view, one copy (the view itself is copied by every task)
#define RADIO_T3_DGNA	15	// T3_DGNA_MAX
typedef struct {
	bool on;		// a trunked system is running
	uint8_t sys;		// the channel's codeplug system, n + 1 (0: a conventional channel, or the debug link's system)
	bool unavail;		// the channel is trunked and its system isn't set up (dmr-trunking.md 12.4)
	uint8_t fallback;	// 12.5: 0 off, 1 on the fallback channel, 2 looking for the TSCC from it
	uint32_t fallbacks, backs;	// times the radio went to the fallback channel, and came back from it
	uint8_t state;		// t3_state_t
	uint8_t reg;		// t3_reg_t
	uint16_t polls, poll_fails;	// as radio_t3_brief_t's: kept over a restart of the engine
	uint16_t other;		// as radio_t3_brief_t's
	uint8_t other_fid;	// as radio_t3_brief_t's
	uint8_t why;		// as radio_t3_brief_t's
	bool refused;		// as radio_t3_brief_t's
	bool ip_gw;		// off-net IP goes to the system's IP gateway (IPI), not the conventional off-net ID
	bool ip_advised;	// the system took the radio's IP address at registration (6.4.11)
	bool confirmed;
	uint16_t syscode;	// C_SYScode of the confirmed TSCC
	uint16_t tscc_lcn;
	uint32_t rx_hz, tx_hz;	// where the radio is tuned
	uint8_t slot;		// 0 both (the TSCC), 1 / 2 a payload slot
	uint8_t cc;
	uint8_t aloha_mask, aloha_sf, aloha_nrand, aloha_backoff, aloha_reg;
	uint32_t call_dst, call_src;
	bool call_group, call_ours;
	uint8_t ax_svc, ax_result, ax_reason, ax_state;
	bool ptt_wait;		// PTT held, waiting for the grant
	bool can_talk;
	bool unverified;	// the last PDU taken failed its CRC (the channel's Accept invalid CRC): listen-only
	uint8_t last_rx_op, last_rx_slot;	// the last CSBK heard: opcode, slot
	uint8_t last_tx_op;	// the last CSBK sent (0xFF none)
	uint32_t last_rx_ms, last_tx_ms;
	uint32_t ticks;		// slot ticks handed to the engine
	uint32_t csbk, crc_bad, crc_taken, grants, followed, unmapped, returns, hunts, foreign, learned, sent, ra_tries;
	uint32_t lent;		// short LCs saying the TSCC's slot is lent to a call (composite TSCC)
	uint32_t lent_calls;	// call bursts on the TSCC's slot taken as lent, no short LC heard (t3_ms_call_burst)
	// Roaming (the t3_roam section)
	uint32_t votes, vote_moves, weak_leaves;	// adjacent TSCCs sampled, moved to; TSCCs left as weak
	uint32_t weak_hold_ms;		// the hold on leaving a weak TSCC last set (0: none)
	uint32_t adj_refused;	// adjacent sites announced but not authorized
	int16_t level_dbm;	// the tuned channel's averaged level (0: none yet)
	int16_t leave_dbm;	// the threshold in force
	uint16_t reg_area;	// the area registered in
	uint8_t dmrla;
	bool vote_on, hunt_strict;	// sampling an adjacent TSCC; hunting away from a weak one
	uint8_t ctrl_from;	// the control channels hunted now begin with this entry of the system (0: the first)
	uint8_t nadj_old;	// adjacent sites pushed out of adj[]
	uint8_t nadj;		// adjacent sites heard last, then each
	struct {
		uint32_t rx_hz;
		uint16_t sys14;
		uint8_t prio;	// confirmed priority << 4 | adjacent priority (table 6.81)
		int16_t dbm;	// when last sampled, 0: never
		uint32_t sampled_ms;
	} adj[4];		// T3_ADJ_MAX
	uint32_t send_fail;	// sends refused or failed and dropped (the engine retries what needs it)
	// Each reason (8 bits, saturating): a retune held, not on the slot asked for, PTT talking or transmitting, the TX
	// limit, TX inhibit (or a critical battery, a hardware option pending), the radio refused to key, the stack
	// refused the list (send_data_busy: of those, busy with another data list), the stack took the list but did not
	// send it
	uint8_t send_held, send_slot, send_talk, send_limit, send_inhibit, send_key, send_stack, send_data_busy, send_err;
	// TX→RX turnaround: from the end of a transmission on the system to the first burst heard after it (the
	// site's answer to a random access comes 4 slots, 120 ms, after the access began)
	uint32_t turns;
	uint16_t turn_ms, turn_max_ms;	// the last, the most
	uint32_t turn_slow;	// turnarounds over 90 ms: the first frame for an answer at +4 slots was lost
	uint8_t last_tx[12];	// the last CSBK sent, CRC included (T3_CSBK_BYTES)
	uint32_t at_known;	// slot ticks with the CACH's AT bit read, and of those, busy
	uint32_t at_busy;
	uint16_t last_unmapped;
	uint32_t own_id;
	uint8_t ax_info;	// Response_Info of the last final acknowledgement (a poll's answer)
	uint8_t own_status;	// sent in answer to a poll
	uint8_t reg_tgs;	// talkgroups in the last registration's subscription list (0: none sent)
	// The last four random access bursts, oldest first (t3_ms.h ra_log): sent at tx_ms in tx_slot; answered rx_ms
	// later (0: not) in rx_slot by opcode op, frames TDMA frames after it
	struct {
		uint32_t tx_ms;
		uint16_t rx_ms;
		uint8_t tx_slot, frames, rx_slot, op;
		uint16_t air_ms;	// on air this long after tx_ms (0: not reported)
	} ra[4];
	uint8_t nra;
	uint8_t reg_tg_ok;	// which the TSCC accepted: bit 6 the first
	bool call_data;		// the call followed is packet data (PD_GRANT, TD_GRANT)
	bool pd_wait;		// the data service's packet waits for its data channel
	bool stunned;		// stunned by the TSCC: no user services (6.4.9)
	uint32_t stuns, revives;
	bool auth_key;		// the system has an authentication key
	uint32_t auths;		// challenges answered
	uint32_t massregs, moves;	// MassReg broadcasts and C_MOVEs taken
	uint8_t ps_rq, ps_offset;	// power save granted (0: none)
	bool asleep;
	uint32_t sleeps;
	bool csc_valid;		// the Common_Slot_Counter is known (a C_SYS_Parms short LC heard while camped)
	uint8_t ahoy_kind;	// the last C_AHOY to the radio on the TSCC: Service_Kind, source, when (0: none)
	uint32_t ahoys, ahoy_src, ahoy_ms;
	uint16_t csc;		// the CSC of the last C_SYS_Parms taken
	uint32_t slc_ok, slc_bad;	// CACH short LCs the modem reported since boot: good CRC, bad CRC
	bool rx_off;		// the receiver is off for power save (boards with rx_sleep_dmr)
	uint32_t rx_offs, rx_off_ms;	// times it went off, and for how long in all
	uint32_t dgna[RADIO_T3_DGNA];	// DGNA (6.6.8): the list, the One-key, the alias mode's 16th
	uint8_t ndgna;
	uint32_t dgna_onekey, dgna_alias_tg, dgnas;
	uint32_t divert_to;	// the last call answered diverted (6.6.7.2): its new destination
	bool divert_group;
	uint32_t als_calls;	// Ambient Listening calls the radio transmitted on
	bool call_als;		// the call followed is one
	bool killed;		// killed by the system (6.4.10): kept until a factory reset (settings t3_kill)
	uint32_t kills, tscc_auth_fails;
	bool st_group;		// the last status heard: to a talkgroup
	uint8_t st_value;
	uint32_t st_count, st_src, st_dst, st_ms;
	// The last short data heard (sd_len octets of sd_data, in UDT_Format sd_format)
	bool sd_group;
	uint8_t sd_format, sd_len;
	uint8_t sd_data[46];	// T3_UDT_MAX
	uint32_t sd_count, sd_src, sd_dst, sd_ms;
#if CONFIG_DMR_TRUNK_GW
	// The last caller's number a gateway sent (CLI): cli_n BCD digits, the first in the high nibble
	bool cli_group;
	bool call_cli;		// the call followed is that gateway's, and the number is its caller's
	uint8_t cli_n;
	uint8_t cli_bcd[22];	// T3_DIAL_MAX / 2
	uint32_t cli_count, cli_gw, cli_dst, cli_ms;
#endif
#if CONFIG_DMR_TRUNK_SUPL
	// The last supplementary user data heard; supl_src 0 until a call names its sender
	bool supl_group;
	uint8_t supl_format, supl_len;
	uint8_t supl_data[46];	// T3_UDT_MAX
	uint32_t supl_count, supl_src, supl_dst, supl_ms;
#endif
} radio_t3_view_t;
#endif

#if CONFIG_RADIO_DETOUR
// A detour (docs/spec/debuglink.md 7.4): temporary settings the radio reverts by itself at a deadline. armed while one
// runs; the rest is the last detour's summary, taken at its return
typedef struct {
	bool armed;		// the home state is kept, settings saves are held, the backstop runs
	bool returning;		// the return waits for a transmission to end
	bool restored;		// the last return found the home position, frequencies and settings back
	uint8_t why;		// RADIO_DETOUR_WHY_*: what ended the last detour
	uint16_t count;		// detours ended since start
	uint8_t mode;		// radio_mode_t in force just before the last return
	uint32_t rx_hz;		// ... and the receive frequency
	uint32_t ms;		// the last detour's length
	uint32_t rx_ms;		// ... its time receiving (RS_RX), and the receptions
	uint16_t rx_count;
	uint16_t tx_count;	// ... transmissions (RS_TX), refused ones (RS_TX_DENIED)
	uint16_t tx_denied;
	uint32_t tx_ms;
	int16_t rssi_max;	// ... the strongest RSSI while receiving, dBm (0 = none)
} radio_detour_view_t;

#define RADIO_DETOUR_WHY_ASKED		1	// the debug link's deadline or its RETURN
#define RADIO_DETOUR_WHY_BACKSTOP	2	// the radio core's own deadline: the debug link didn't end it in time
#endif

#define RADIO_LED_GREEN		0x01u	// radio_view_t.leds
#define RADIO_LED_RED		0x02u
#define RADIO_LED_BLUE		0x04u	// CAP_LED_RGB

typedef struct {
	radio_state_t state;
	uint8_t tx_deny;	// tx_deny_t, while RS_TX_DENIED
	// The tx_deny_t a PTT on the channel would get now (TXDENY_NONE: it would key), kept current without keying, so a
	// host tool checks a frequency before it plans a transmission there
	uint8_t tx_check;
	// Why the channel can't send DMR data now (tx_deny_t, TXDENY_NONE: it can), asked before a send so the user sees
	// the reason instead of a send that never went: data_deny for signaling (radio check, call alert), packet_deny for
	// packet data (text, positions), which the channel's encryption can also hold back
	uint8_t data_deny;
	uint8_t packet_deny;
	uint8_t leds;		// RADIO_LED_* bits: what the radio core drives its LEDs to (board.power->led)
	bool vfo;		// tuning a frequency by hand rather than a channel
	uint8_t vfo_index;	// which VFO: 0, or 1 the second (dual watch gives each channel its own)
	uint16_t zone_index;
	uint16_t zone_pos;	// position in the zone, 0-based
	uint16_t zone_size;
	uint16_t channel_number;	// codeplug channel number, 0 in VFO
	char zone_name[CODEPLUG_NAME_LEN + 1];
	channel_t ch;		// what the radio is set to now (VFO: the VFO settings, with ch.name "VFO")
	uint8_t power;		// effective board power level index
	bool temporary;		// a temporary change (P7) is in effect on this channel
	uint8_t temp;		// which settings are temporary changes: RADIO_TEMP_* bits (temporary == (temp != 0))
	uint8_t split;		// talkaround or reverse for now (RADIO_SPLIT_*, radio-features.md 6.3): ch has the
				// frequencies and tones in effect, the channel keeps its own; temporary is set with it
	bool split_ok;		// a duplex channel: radio_req_split can change split
	uint8_t squelch;	// 0 = open .. 9 = tight
	bool monitor;		// squelch held open by the user
	bool tone_ok;		// the RX tone or code is heard (debounced; true when the channel has no RX tone)
#if CONFIG_SYNTH_LOCK
	bool rx_unlocked;	// the receiver's synthesizer can't lock here (radio_status_t.unlocked): no TX either
#endif
	int16_t rssi_dbm;
	uint8_t noise;
	uint8_t sql_close;	// polls over the close line the squelch's last close took (1 or 2 as a carrier goes, more
				// after a voice peak hold); 0 none yet
	uint32_t tx_elapsed_ms;	// time in TX, while RS_TX
	bool tx_auto;		// that TX is the radio's own, not the user's: a data list (ARS, an ACK), a roaming probe, an
				// APRS beacon. It doesn't light the screen (radio_view_wakes)
	bool aprs_tx;		// APRS has keyed the FM transmitter; the channel in ch is not the one on air
	bool rx_off_band;	// the channel's receive frequency is outside the board's bands: silent, and no TX either
				// (here: a padding hole)
	uint32_t last_tx_ms;	// hal_millis() when the last transmission began, 0 = none yet
	uint16_t tot_s;		// TX time-out, 0 = none
	uint32_t last_rx_ms;	// hal_millis() at the end of the last reception, 0 = none yet
	uint32_t vfo_step_hz;	// the VFO's step in use: as set, or with vfo_step_auto the width's (12.5 or 25 kHz); in
				// the broadcast band always the broadcast step
	bool vfo_step_auto;
	uint8_t vfo_drop;	// a saved VFO's mode that this build or board can't run, + 1 (it came back in the default
				// mode instead); 0 none. Set at power-up only
	codeplug_source_t source;
	bool hotspot;		// the radio is an MMDVM hotspot: the host link drives the modem, channel keys are off
	uint8_t hs_power;	// the board power level the hotspot keys, while hotspot
	// Scan (CONFIG_SCAN; all 0 otherwise)
	uint8_t scan;		// scan_kind_t: 0 off, 1 zone, 2 VFO, 3 dual watch
	uint8_t scan_phase;	// scan_phase_t: listen, probe, hold, resume, paused
	uint8_t scan_skipped;	// nuisance-deleted stops
	uint16_t scan_probes;	// this scan: stops probed (a carrier at the end of the dwell)
	uint16_t scan_synced;	// ... stops where sync was heard (DMR: bursts with the channel's color code)
	bool rx2;		// dual watch hears both channels at once: the second receiver has the one not selected
	uint8_t dual_busy;	// dual watch on one receiver: bit i, channel i had a call (FM: a carrier) when the receiver last
				// looked at it during the wait after a call on the other (shown, not played)
	uint8_t dual_sel;	// dual watch: the selected channel as last asked for (0 A, 1 B); the UI follows a change
				// it didn't ask for (the debug link)
	uint8_t dual_stops;	// counts dual watch stops by radio_req_scan (stop, cancel, toggle) or a trunked system's
				// start: the UI keeps it off
	// FM extras
	bool tot_warning;	// TX: the time-out is near (tot_warn_s)
	bool tone_burst;	// TX: the 1750 Hz burst is on
	bool roger;		// TX: the roger beep is being sent after the PTT release
#if CONFIG_FOX_HUNT
	// Fox hunt (radio-features.md, "Fox hunt"; radio_req_hunt, radio/radio_hunt.h)
	bool hunt;		// on: the receiver is the hunt's meter
	uint8_t hunt_why;	// radio_hunt_why_t: why it last stopped or was refused
	int16_t hunt_level;	// the smoothed strength, dBm, the attenuator's cut added back
	int16_t hunt_raw;	// the last reading as the receiver gave it (at the reduced gain)
	int16_t hunt_peak;	// the strongest level since the start or the last peak reset
	int16_t hunt_ref;	// the zero, with hunt_zeroed
	int16_t hunt_lo;	// the meter's window: hunt_lo .. hunt_lo + HUNT_SPAN_DB
	bool hunt_zeroed;
	bool hunt_reading;	// a reading came in since the start or the last retune (else the levels mean nothing yet)
	uint8_t hunt_strength;	// 0..100, what the sound follows (hunt_strength)
	uint8_t hunt_step;	// the attenuator's step, 0 = off
	uint16_t hunt_offset_khz;	// its offset off the fox's frequency, kHz
	uint8_t hunt_harm;	// the harmonic the receiver listens on, 1 = the fox's own frequency
	uint8_t hunt_harms;	// bit n: harmonic n can be received now (board_in_band; bit 1 always)
	uint8_t hunt_harm_drops;	// counts falls back to the fox's frequency (the UI says so on a change)
	uint8_t hunt_audio;	// hunt_audio_t
	uint32_t hunt_rx_hz;	// where the receiver listens now
#endif
	// DTMF (CONFIG_DTMF; radio-features.md 3.7)
	bool dtmf_ready;	// a digit key would send its tone now (FM TX with PTT held, nothing else on the air)
	char dtmf;		// the digit sounding, 0 = none
	char dtmf_digits[RADIO_DTMF_SHOWN + 1];	// the last digits sent in this transmission (oldest first)
	uint16_t dtmf_sent;	// digits sent since start-up
	bool vox_keyed;		// TX keyed by VOX
	bool vox_on;		// VOX listens on this channel (the settings' vox, the channel, an FM channel)
	bool rx_sleeping;	// battery save: the receiver is off for now
	bool am_fault;		// the air band refused by the board (with am, below)
	// Battery
	uint8_t battery;	// radio_batt_t
	uint8_t battery_pct;	// board.power->battery_pct(), 0 if unknown
	uint16_t battery_mv;
	uint16_t supply_mv;	// board.power->supply_mv() where the radio measures its supply (board_volts), else 0
	bool power_off;		// the radio core asks to be switched off (critical battery, battery_off_s)
	int8_t volume;		// percent last passed to hal_radio_t.volume (the knob, the override or the step), -1 = none yet
	uint8_t volume_src;	// radio_volume_src_t: where that level comes from
	uint8_t volume_step;	// the stored step (0..RADIO_VOLUME_MAX); in force when volume_src is RVOL_SOFT
	int8_t volume_override;	// the debug link's step in force over the knob (RVOL_OVERRIDE), -1 = none
	int8_t volume_knob;	// where the volume knob is, 0..100 %, even when it isn't setting the volume; -1 = not read
	int8_t volume_b;	// a second knob's position 0..100 % (side B, hal_power_t.volume_b), -1 = none
	// Air band (CONFIG_AM_RX; docs/spec/airband-and-broadcast.md 3): the receiver demodulates AM on this channel or
	// VFO frequency (an FM channel in 108-137 MHz on a radio that can); receive only. noise then holds the AM
	// squelch's value from the RSSI (radio/radio_am.h). am_fault (above, in a padding hole): the frequency is in the
	// air band but the board refused AM (no AM receiver on this unit, or not calibrated), so it is received in FM
	bool am;
	// Broadcast FM (CONFIG_BCAST_FM; airband-and-broadcast.md 4): an FM channel or the VFO in the broadcast
	// receiver's range plays on that receiver; receive only. noise and rssi_dbm then come from it (radio_bcast.h).
	// bcast_fault: the receiver didn't answer or refused the frequency
	bool bcast;
	bool bcast_fault;
	uint32_t bcast_khz;		// what the receiver reports it is tuned to, for the debug link (0 = not playing)
#if CONFIG_DMR
	radio_dmr_view_t dmr;
#endif
#if CONFIG_DMR_ROAMING
	radio_roam_view_t roam;
#endif
	bool tx_released;	// FM: PTT is up and the sub-audio tail runs
#if CONFIG_P25
	radio_p25_view_t p25;	// P25 conventional (docs/spec/p25.md 7): the call heard, the engine's transmit state
#endif
#if CONFIG_NXDN
	radio_nxdn_view_t nxdn;	// NXDN conventional (docs/spec/nxdn.md 6): the same
#endif
#if CONFIG_YSF
	radio_ysf_view_t ysf;	// YSF DN (docs/spec/ysf.md 5): the same
#endif
#if CONFIG_DMR_TRUNK
	radio_t3_brief_t t3;
#endif
#if CONFIG_RADIO_DETOUR
	radio_detour_view_t detour;
#endif
} radio_view_t;

// view.temp bits
#define RADIO_TEMP_POWER	0x01u
#define RADIO_TEMP_SQUELCH	0x02u
#define RADIO_TEMP_BW		0x04u
#define RADIO_TEMP_TX_TONE	0x08u
#define RADIO_TEMP_RX_TONE	0x10u
#define RADIO_TEMP_TS		0x20u	// DMR timeslot (radio_req_dmr_timeslot)
#define RADIO_TEMP_CC		0x40u	// DMR color code (radio_req_dmr_color_code)
#define RADIO_TEMP_MODE		0x80u	// FM <-> DMR <-> P25 <-> NXDN <-> YSF (radio_req_mode)

// view.split: on a duplex channel, a transmit and receive frequency other than the channel's, for now
#define RADIO_SPLIT_OFF		0u	// the channel's own: through the repeater
#define RADIO_SPLIT_TALKAROUND	1u	// transmit on the receive frequency, the FM TX tone the RX tone
#define RADIO_SPLIT_REVERSE	2u	// the two frequencies and FM tones swapped
#define RADIO_SPLIT_COUNT	3u

// Which tone radio_req_tone sets
#define RADIO_TONE_TX		0x01u
#define RADIO_TONE_RX		0x02u
#define RADIO_TONE_BOTH		(RADIO_TONE_TX | RADIO_TONE_RX)

// The locks of the services any task calls. Before board_init: a task it creates (the GPS driver's) that was inside a
// service without the lock would leave through the unlock
void radio_core_locks(void);
void radio_core_start(void);
// A consistent copy of the current state
void radio_get_view(radio_view_t *v);
#if CONFIG_DMR
// The caller id's DMR ID database text, whole, if id is the last caller the radio looked up (the view's src_name is
// that text cut to a contact name's length). False otherwise
#define RADIO_CALLER_TEXT_MAX	48	// DMR_IDDB_TEXT_MAX
bool radio_caller_text(uint32_t id, char *out, size_t len);
// The last caller's text kept whole (the radio task's, its published copy)
typedef struct {
	uint32_t id;
	char text[RADIO_CALLER_TEXT_MAX + 1];
} radio_caller_t;
#endif
// The battery monitor's level is low or critical (any task, without copying the view); false before the radio task runs
bool radio_battery_low(void);
// The current channel settings, with nominal satellite frequencies when Doppler tracking is active
void radio_get_channel_profile(channel_t *ch);
#if CONFIG_SATELLITE_TLE
bool radio_get_satellite_path(satellite_path_view_t *path);
bool radio_get_satellite_view(radio_satellite_view_t *view);
void radio_req_satellite_scan(bool enabled);
void radio_get_satellite_scan(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes);
bool radio_get_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass);
bool radio_get_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary);
bool radio_get_satellite_oldest_tle_epoch(uint32_t *epoch);
uint32_t radio_get_satellite_generation(void);
#endif

// The view as the screen shows it. After PTT release a DMR call still runs to the end of its superframe, up to about
// half a second, and FM can send a roger beep and a sub-audio tail. The screen follows the key, so the radio does not
// look stuck in TX; the LED still shows the RF
static inline void radio_view_for_screen(radio_view_t *v)
{
#if CONFIG_DMR
	if (v->state == RS_TX && v->ch.mode == RADIO_MODE_DMR && v->dmr.tx_released)
		v->state = RS_IDLE;
#endif
	if (v->state == RS_TX && (v->tx_released || v->roger))
		v->state = RS_IDLE;
}

// Just the view's state, for a caller short of stack (the view is some 0.7 KB)
radio_state_t radio_get_state(void);
// Just the view's zone index and position and the zone's size (0 while none is loaded), likewise. False while the
// radio would refuse radio_req_zone_pos (transmitting, a hotspot)
bool radio_get_zone_pos(uint16_t *zone, uint16_t *pos, uint16_t *size);
#if CONFIG_DMR_TRUNK
// Runs fn on the whole trunking view as published with the view, under its lock (no copy: the view is 0.5 KB); fn
// must be short and take no other lock
void radio_with_t3_view(void (*fn)(const radio_t3_view_t *x, void *ctx), void *ctx);
#endif
#if CONFIG_DMR_ROAMING
// Roaming's detail (radio_roam_detail_t) to fn, under the view's lock: fn formats it, keeps no pointer
void radio_with_roam_detail(void (*fn)(const radio_roam_detail_t *d, void *ctx), void *ctx);
#endif
// Bumped on every visible change, so the UI can redraw only when needed
uint32_t radio_view_serial(void);

// Requests taken by the radio task, and lost to a full queue, since start-up
void radio_req_stats(uint32_t *handled, uint32_t *dropped);
#if CONFIG_RADIO_DETOUR
// A detour (docs/spec/debuglink.md 7.4). Mark: keep the home state (position, temporaries, talk target, the P25 and
// NXDN settings), hold the settings saves and arm the backstop backstop_ms from now (a detour already armed: only the
// backstop moves). Refused, so view.detour.armed stays false, while settings wait for their save or in hotspot mode.
// Return: everything back as marked, the held settings changes dropped; while transmitting, at the transmission's end
// (the PTT is released first). Both posted with a wait: a dropped return would leave the deadline to the backstop
#define RADIO_DETOUR_MARK	1
#define RADIO_DETOUR_RETURN	2
bool radio_req_detour(uint8_t op, uint32_t backstop_ms);
// The published view.detour.armed, without copying the view
bool radio_detour_armed(void);
void radio_get_detour(radio_detour_view_t *d);	// just the view's detour, for a caller short of stack
#endif

// Requests (queued, handled by the radio task)
void radio_req_channel_step(int8_t dir);	// next / previous channel in the zone, wraps
void radio_req_zone_pos(uint16_t pos);		// jump to a position in the zone
void radio_req_zone(uint16_t index);
void radio_req_vfo(bool on);
void radio_req_vfo_step(int8_t dir);
void radio_req_vfo_set(uint32_t hz);		// RX frequency; TX keeps a split's offset where it can transmit, else = RX
void radio_req_vfo_set_tx(uint32_t rx_hz, uint32_t tx_hz);	// both given; equal is simplex
void radio_req_vfo_tx(uint32_t hz);		// the VFO's TX frequency (split), 0 = simplex; in the VFO only
// Copy to VFO: what is in effect on the channel now (temporary changes too) becomes the VFO's own settings and the VFO
// opens; the channel is unchanged (docs/spec/dmr-voice.md 2.2). Nothing changes when radio_vfo_copy_check refuses
void radio_req_vfo_copy(void);
#if CONFIG_SATELLITE_TLE
bool radio_req_satellite_tracking(bool enabled, uint8_t record_index);
void radio_req_satellite_arm(void);
#endif
typedef enum {
	VFO_COPY_OK,
	VFO_COPY_NO_VFO,	// the build has no VFO
	VFO_COPY_NO_MODE,	// the channel's mode has no VFO in this build (with CONFIG_VFO: FM with CONFIG_FM, DMR with CONFIG_DMR)
	VFO_COPY_OUT_OF_BAND,	// a frequency outside the board's bands: the VFO can't hold it
	VFO_COPY_ALREADY,	// already in the VFO (the VFO is not a channel)
} radio_vfo_copy_t;
// Whether the VFO can take ch (the channel on view); implemented in radio_sm.c, safe to call from any task
radio_vfo_copy_t radio_vfo_copy_check(const channel_t *ch, bool in_vfo);
// The check on the shared view, then the request when it passes (the debug link); returns the check's answer
radio_vfo_copy_t radio_req_vfo_copy_checked(void);
// The VFO's step (Up / Down, VFO scan), kept in the settings: 1 kHz .. 1 MHz; RADIO_AM_STEP_833 (8333) is the exact
// 8.33 kHz air band grid (radio/radio_am.h); 0 = auto, the width's: 12.5 kHz, 25 kHz wide or in the air band
void radio_req_vfo_step_size(uint32_t hz);
void radio_req_ptt(bool down);
// PTT for a host audio session (USRP, docs/spec/usb-audio.md): the host's samples go on air instead of the microphone
// (FM: through the board's audio tap, refused without one; DMR: into the encoder, core/usbaudio/audio_mux.c). Up is
// radio_req_ptt(false)
void radio_req_ptt_host(bool down);
void radio_req_monitor(bool down);
// The monitor key released after its hold function ran (keyassign.h): FM closes the squelch, DMR doesn't toggle
void radio_req_monitor_held_up(void);
// The FM monitor latch on (a press on DMR, nothing on P25, NXDN and YSF) or off; tune() ends it on another channel or
// a mode that isn't FM
void radio_req_monitor_latch(bool on);
void radio_req_power(int8_t dir);		// temporary change of power level, wraps
void radio_req_squelch(int8_t dir);
void radio_req_clear_temporary(void);		// BACK on Home: revert temporary changes
// Talkaround, reverse or the channel's own frequencies (RADIO_SPLIT_*), a temporary change on a duplex channel
// (view.split_ok). Refused while transmitting
void radio_req_split(uint8_t split);
void radio_req_retune(void);			// tune again now, or after the transmission (the reference trim changed)
void radio_req_reload(void);			// the settings' preferences changed (squelch, master power, DMR ID)
// FM bandwidth and sub-audio. On a channel these are temporary changes (P7); in the VFO they change the VFO itself.
// Refused on DMR channels, while transmitting, and for tones tones_valid() rejects
void radio_req_bandwidth(radio_bw_t bw);
void radio_req_tone(uint8_t which, subtone_t tone);	// which: RADIO_TONE_TX, RADIO_TONE_RX or RADIO_TONE_BOTH
#if CONFIG_DMR || CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF
// The current channel's or the VFO's mode (radio_mode_t): FM, DMR, P25 (CONFIG_P25), NXDN (CONFIG_NXDN) or YSF
// (CONFIG_YSF). On a channel a temporary change; in the VFO its own, kept with it (a saved P25, NXDN or YSF VFO comes back in its default
// mode where the build or the board doesn't run that mode). Refused while transmitting, in hotspot mode, in a listen
// band, and for a mode the build, the board or the VFO doesn't have
void radio_req_mode(uint8_t mode);
#endif
#if CONFIG_P25
// The P25 settings (RAM only, radio_p25.h): copied now, in force from the radio task's next turn
void radio_req_p25_settings(const radio_p25_settings_t *s);
#endif
#if CONFIG_NXDN
// The NXDN settings (RAM only, radio_nxdn.h): the same
void radio_req_nxdn_settings(const radio_nxdn_settings_t *s);
#endif
#if CONFIG_YSF
// The YSF settings (RAM only, radio_ysf.h): the same
void radio_req_ysf_settings(const radio_ysf_settings_t *s);
// A room command to the node (docs/spec/ysf.md 9; YSF_WX_*: arg the room ID for CONNECT, the first entry for ALL,
// text for SEARCH). Sent as a short transmission on a YSF channel, refused as PTT would be (view.tx_deny says why)
void radio_req_ysf_wx(uint8_t cmd, uint32_t arg, const char *text);
#endif
#if CONFIG_DMR
void radio_req_reply_cancel(void);		// BACK on Home: end the DMR reply window
// Talk to someone else for now (until the channel changes or radio_req_dmr_target_clear): a typed ID or talkgroup,
// a codeplug contact, or back to whoever was heard last (their ID for a private call, the talkgroup for a group call).
// In the VFO a typed ID or a contact is the VFO's own talk target, kept with its settings (CONFIG_VFO with CONFIG_DMR); the call
// back is for now as on a channel
// saving is true only for the provisional choice made while writing a channel's default contact.
void radio_req_dmr_target(uint32_t id, bool private_call, bool saving);
void radio_req_dmr_contact(uint16_t index);
void radio_req_dmr_call_back(void);
void radio_req_dmr_target_clear(void);
// On-the-fly channel changes (temporary, P7; undone by radio_req_clear_temporary, kept by a save to the channel).
// Refused while transmitting and in hotspot mode. Timeslot and color code only on a DMR channel (or in the DMR VFO);
// the timeslot beats a contact's timeslot override. The mode change retunes (the call stack starts or stops). In the
// VFO these are the VFO's own settings, kept with it (not temporary, no dot on Home); the mode needs both
// CONFIG_FM and CONFIG_DMR
void radio_req_dmr_timeslot(uint8_t ts);	// 1 or 2
void radio_req_dmr_color_code(uint8_t cc);	// 0..15
// The VFO's SFR role (CONFIG_SFR, docs/spec/sfr.md 4): a as a codeplug channel's SFR byte A, role bits 0 = none; the
// outbound color code is the VFO's own. Saved with the VFO; refused outside it, while transmitting and in hotspot mode
void radio_req_vfo_sfr(uint8_t a);
// Hear all latched on (every talkgroup on our slot, as while MONITOR is held) until off or the channel changes
void radio_req_dmr_hear_all(bool on);
#if RFOUNDRY_PACKET_MODEM
// Count the voice frames a modem with its own vocoder plays, for a test (HAL_VF_RELAY, ambeVoiceRxCount): RAM only
void radio_req_voice_copy(bool on);
bool radio_voice_copy(void);
#endif
// The talk target focused in a list (the UI calls it on every focus change; id 0 = none). A PTT press while one is
// focused transmits to it once (one-shot) and keeps it as the talk target for the reply window, then the channel's
// (or the chosen) target is back. BACK on Home (radio_req_reply_cancel) ends it at once
void radio_req_dmr_focus(uint32_t id, bool private_call);
#if CONFIG_DMR_PRIVACY
// Load a basic privacy key (type dmrPrivacyType_t, 0 = off). Held in RAM until changed or the radio restarts
void radio_req_dmr_privacy(uint8_t type, uint16_t key);
#endif
#endif
// Scan (CONFIG_SCAN; no-ops otherwise). A zone scan starts from the current channel, a VFO scan steps the VFO by its
// step between lo_hz and hi_hz (both 0: the band the VFO is in), dual watch alternates between the current channel
// and zone position pos. Stop stays where the scan is, cancel goes back to where it started. Nuisance leaves the
// current stop out until the scan ends and moves on. Any channel, zone or VFO change, PTT, or hotspot mode stops it
// (dual watch: PTT doesn't, and a change starts from the selected channel; radio_req_dual)
typedef enum { RSCAN_STOP, RSCAN_ZONE, RSCAN_VFO, RSCAN_DUAL, RSCAN_CANCEL, RSCAN_NUISANCE, RSCAN_TOGGLE } radio_scan_cmd_t;
void radio_req_scan(uint8_t cmd);		// radio_scan_cmd_t; TOGGLE: stop if scanning, else zone (or VFO in the VFO)
void radio_req_scan_vfo(uint32_t lo_hz, uint32_t hi_hz);
void radio_req_scan_dual(uint16_t pos);		// the current channel (selected) and zone position pos
// Dual watch (CONFIG_DUAL_WATCH; docs/spec/radio-features.md 2.1): the receiver alternates between two channels, each
// a channel of any zone or the VFO (its own settings). ref[sel] is the selected one: PTT retunes to it, transmits,
// and the watch goes on after. Asking again with the same pair only changes the selection. NULL: stop on the
// selected channel
typedef struct {
	bool vfo;
	uint16_t zone, pos;	// a channel: zone index and position in it; a VFO: pos is which, 0 or 1
} radio_dual_ref_t;
void radio_req_dual(const radio_dual_ref_t ref[2], uint8_t sel);
// VFO `index`'s own settings (0 or 1), whether or not the radio is in it now (CONFIG_DUAL_WATCH). False: no frequency
// yet
bool radio_get_vfo(uint8_t index, channel_t *out);
// Dual watch now (CONFIG_SCAN): the two channels, the selected one and the one the receiver is on. False while it is off
bool radio_get_dual(radio_dual_ref_t ref[2], uint8_t *sel, uint8_t *at);
// DMR repeater roaming (CONFIG_DMR_ROAMING; no-op otherwise; docs/spec/dmr-roaming.md 6.1): the current zone's
// roaming flag (stored), roam now (a search at once, clears a lock), lock to the current site (RAM only)
typedef enum {
	RROAM_ZONE_OFF, RROAM_ZONE_ON, RROAM_ZONE_TOGGLE, RROAM_NOW, RROAM_LOCK, RROAM_UNLOCK, RROAM_LOCK_TOGGLE,
} radio_roam_cmd_t;
void radio_req_roam(uint8_t cmd);
// A trunked system (CONFIG_DMR_TRUNK, radio/radio_trunk.h): arg = radio_t3_cmd_t
void radio_req_t3(uint8_t cmd);
// Poll MS dst for its short data (dmr-trunking.md 7.6): the reply comes as a message; t3.poll_fails counts failures
void radio_req_t3_poll(uint32_t dst);
// The digits ("0-9*#", up to 16; "" none) the next call through a dialing gateway sends (dmr-trunking.md 7.6;
// CONFIG_DMR_TRUNK_GW, else ignored). The system in use only: a new start drops them
void radio_req_t3_dial(const char *digits);
// A beep (radio/beep.h beep_t) at the settings' level: key beeps only when key_beep is set (CONFIG_BEEP)
void radio_req_beep(uint8_t beep);
// The same delay_ms later (0 = now): a speaker test can start on a radio whose cable mutes the speaker, after the
// cable is out. A later request replaces one not yet played
void radio_req_beep_after(uint8_t beep, uint32_t delay_ms);
// A vibration pattern (radio/vibe.h vibe_t) on the board's motor (CONFIG_VIBRATE; nothing on a radio without
// hal_power_t.vibrate). Whether an alert vibrates is the caller's setting
void radio_req_vibrate(uint8_t pattern);
// FM 1750 Hz tone burst while on (CONFIG_FM_TX_TONES): keys up if not transmitting, stops when off or max_ms after
// it started (0: no limit but the TX time-out), so a host that goes away can't leave the radio keyed
void radio_req_tone_burst(bool on, uint32_t max_ms);
// Side-key edges: send for at least RADIO_BURST_MIN_MS, then until released.
void radio_req_tone_burst_key(bool down);
// Fox hunt (CONFIG_FOX_HUNT; radio-features.md, "Fox hunt"): on starts it on the channel in use (FM), off stops it
// and gives the receiver back as the channel has it. Never saved. The view's hunt* fields say how it reads
typedef enum {
	RHUNT_WHY_NONE,		// running, or never started
	RHUNT_WHY_STOPPED,	// stopped: the request, a scan or another mode taking the radio
	RHUNT_WHY_NOT_FM,	// the channel isn't an FM one (DMR, the air band, broadcast)
	RHUNT_WHY_BUSY,		// the radio is busy: transmitting, a hotspot, the SFR role, a host audio session
} radio_hunt_why_t;
// radio_req_hunt's commands, with its value
enum {
	RHUNT_OFF,
	RHUNT_ON,
	RHUNT_STEP,		// the attenuator's step (clamped to this radio's last)
	RHUNT_HARM,		// the harmonic: n, 0 the next the radio can receive, RHUNT_HARM_PREV the one before
	RHUNT_AUDIO,		// hunt_audio_t: off, ticks or the fox's own audio
	RHUNT_ZERO,		// 1 zero at the level now, 0 back to the meter
	RHUNT_PEAK,		// the peak from the level now
};
#define RHUNT_HARM_PREV	0xFFu
void radio_req_hunt(uint8_t cmd, uint8_t value);
// The hunt's history, oldest first, a level each HUNT_HIST_MS (dBm, int8): the count copied into out (up to n), 0
// while no hunt runs
uint8_t radio_get_hunt_history(int8_t *out, uint8_t n);
// A DTMF key down / up (CONFIG_DTMF; radio-features.md 3.7): digit '0'-'9', '*', '#', 'A'-'D'. Ignored unless the
// view's dtmf_ready; the tone lasts at least RADIO_DTMF_MIN_MS. The input task sends the keypad's edges (any task)
void radio_req_dtmf(char digit, bool down);
// The view's dtmf_ready as last published, cheap for the input task (false without CONFIG_DTMF)
bool radio_dtmf_ready(void);
// Speaker volume steps (radio-features.md 4.2): 0 (mute) .. RADIO_VOLUME_MAX, passed to hal_radio_t.volume() as a
// percent, round(step * 100 / RADIO_VOLUME_MAX). The step count is this one constant: the stored form, the screens,
// the debug link and the boards' tables follow it. A radio without a volume knob (radio_volume_soft(): the board has
// the hook and hal_power_t.volume() reports -1) is set by the stored step; a radio whose MCU reads the knob follows
// the knob unless the debug link overrides it (radio_req_volume_override)
#define RADIO_VOLUME_MAX	16
#define RADIO_VOLUME_DEFAULT	8
#define RADIO_VOLUME_KNOB	0xFF	// the debug link's "back to the knob" (and, with no knob, back to the default)
typedef enum {
	RVOL_NONE,		// no hook: an analog volume the MCU can't set (it may still read the knob)
	RVOL_KNOB,		// the MCU reads the knob and passes it on
	RVOL_SOFT,		// no knob: the stored step
	RVOL_OVERRIDE,		// a knob radio with the debug link's level in force
	RVOL_HOLD,		// a knob radio holding its level while the keys are locked (radio_req_volume_hold)
} radio_volume_src_t;
void radio_req_volume(uint8_t step);
// The level over the knob (step 0..RADIO_VOLUME_MAX), or -1 to give it back; RAM only. Does nothing without a knob
void radio_req_volume_override(int8_t step);
// Hold the level in force and ignore the knob (the keys are locked), or follow the knob again: it takes the knob's
// level at once. RAM only. Does nothing without a knob
void radio_req_volume_hold(bool hold);
// Whether the level follows a volume knob the MCU reads: Settings > Key lock > Knob when locked is shown only then
bool radio_volume_follows_knob(void);
bool radio_volume_soft(void);
// Whether the MCU can set the speaker level at all (the board has the hook): knob radios accept an override
bool radio_volume_settable(void);
uint8_t radio_volume_percent(uint8_t step);
// A level in percent (the knob) as a step: 0 only at 0 %, at least 1 above it, 100 % and over the top step. Inline:
// the UI uses it without the radio core
static inline uint8_t radio_volume_step_of(uint8_t percent)
{
	unsigned s = (percent * RADIO_VOLUME_MAX + 50u) / 100u;
	return (uint8_t)(percent == 0 ? 0 : s < 1 ? 1 : s > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : s);
}
// settings_t.volume (0 = default, else a stored step) to a step, and back. A byte written by the 0..10 version (1..11)
// is scaled to the new range; the new form has bit 7 set
uint8_t radio_volume_step(uint8_t stored);
uint8_t radio_volume_stored(uint8_t step);
// A beep's level when the MCU sets the speaker volume (the board has hal_radio_t.volume) and that volume doesn't
// reach the PCM path the beeps play on (volume_pcm false): the volume percent last given to the board, up to the
// beep_level setting (cap). volume_percent < 0 (none given yet): the cap
uint8_t radio_beep_level(uint8_t cap, int16_t volume_percent);
// The volume step above which beeps stop getting louder on a radio whose volume scales the PCM path (volume_pcm with
// hal_radio_t.volume_db10): higher steps make the voice louder, not the beeps. The speaker's volume itself never
// changes for a beep
#define RADIO_BEEP_VOLUME_STEP	7
// A beep's level on such a radio: level softened by the gain the volume gives over the cap step's (db10_now - db10_cap,
// in tenths of a dB), so the beep sounds as loud as at the cap step. At or below the cap: level. At least 1 while level
// isn't 0
uint8_t radio_beep_pcm_level(uint8_t level, int db10_now, int db10_cap);

// Settings: radio_settings_default() fills the built-in defaults; set copies them in and applies them. get answers
// with the last ones set until the radio task has taken them in, so a caller that reads, changes one field and sets
// (the UI, the debug link) keeps every other caller's change, its own earlier ones included
void radio_settings_default(radio_settings_t *s);
void radio_set_settings(const radio_settings_t *s);
void radio_get_settings(radio_settings_t *s);
// Two of its fields, without a copy of all of it on the caller's stack: the SFR rx mode and the CW ID interval
void radio_get_sfr_settings(uint8_t *rx, uint8_t *cwid);
// view.power_off without copying the view (the housekeeping task polls it)
bool radio_power_off_wanted(void);
// A transmission runs (radio_get_view's state, without the copy)
bool radio_transmitting(void);
// Switching off: the radio core sends what has to go out first (the ARS deregistration). radio_power_off_busy() is
// true until that is done; the caller gives up after a few seconds (gotcha 7.4)
void radio_req_power_off(void);
bool radio_power_off_busy(void);
// The radio is still running after a power off (the knob holds the supply): back to normal operation
void radio_req_power_off_cancel(void);
// The backlight percent for the UI: batt_backlight_pct with the settings and the current battery level
uint8_t radio_backlight_pct(uint8_t brightness, uint32_t idle_ms);
// The radio does something the user would want to see, so the backlight comes on: a transmission they keyed, a
// refused PTT, a call that plays (DMR) or an open squelch (FM). Not the radio's own traffic: ARS, ACKs, location
// answers, roaming probes, APRS beacons, muted APRS audio, data or calls it receives but doesn't play, a broadcast
// program, a hotspot.
// What reaches the user as a message, a call alert or an emergency wakes it through the UI (its banner)
bool radio_view_wakes(const radio_view_t *v);
#if CONFIG_HOTSPOT
// Bumped when the hotspot engine reports a change (hotspot_radio_ops_t.changed), for the UI's hotspot screen
uint32_t radio_hotspot_serial(void);
#endif

#endif
