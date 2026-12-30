// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The APRS engine (docs/spec/aprs.md): who we are, where we are, when to beacon, what to send, and what was heard.
// It runs in the radio task (aprs_tick from radio_sm_poll). On FM it is a source of the packet layer (core/packet):
// its frames go into the layer's queue, the radio core keys the layer's job (CSMA on the APRS frequency, back to the
// user's channel), and frames received come to it from the layer's receive path. The UI, the debug link and the host
// link reach it through the calls marked "any task", which take the lock set with aprs_set_lock.
//
// CONFIG_APRS is the engine: the settings, the beacon triggers, the view. It sends through two backends, each built
// by its own switch and working without the other: AX.25 / AFSK on FM with everything packet (CONFIG_APRS_AFSK:
// messages, KISS, APRS-IS, receive) and position reports over DMR (with CONFIG_DMR).
//
// Nothing is transmitted until the user turns APRS transmit on (or presses "send now"), the callsign is set and the
// APRS frequency is in an amateur band the radio may transmit in (docs/spec/aprs.md 3).
#ifndef RFOUNDRY_APRS_H
#define RFOUNDRY_APRS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "packet/ax25.h"
#include "position/position.h"

// Destination: our registered tocall APRDF?, the sixth character the board's (board.toml aprs_tocall, passed in by the
// build; docs/spec/aprs.md 4.2). "0" is no radio: the host tests
#ifndef APRS_TOCALL_ID
#define APRS_TOCALL_ID		"0"
#endif
#define APRS_TOCALL		"APRDF" APRS_TOCALL_ID
#define APRS_SSID_DEFAULT	7		// handheld
#define APRS_DMR_WAIT_MS	30000u		// a digital beacon waits this long for the DMR channel (aprs.md 8)
#define APRS_DMR_DST_DEFAULT	310999u		// BrandMeister's APRS gateway, <master MCC>999 (310999 for US masters)
#define APRS_LEVEL_DEFAULT	50
#define APRS_TXDELAY_DEFAULT	30		// 300 ms of flags
#define APRS_INTERVAL_DEFAULT	600		// s, when automatic beacons are turned on without SmartBeaconing
#define APRS_STATUS_MAX		40
#define APRS_STATIONS		12
#define APRS_MESSAGES		4
#define APRS_MSG_TRIES		3

typedef enum {
	APRS_REGION_NA, APRS_REGION_EU, APRS_REGION_AU, APRS_REGION_NZ, APRS_REGION_JP, APRS_REGION_CN,
	APRS_REGION_CUSTOM, APRS_REGION_COUNT,
} aprs_region_t;

typedef enum {
	APRS_PATH_NONE, APRS_PATH_WIDE1, APRS_PATH_WIDE1_WIDE2, APRS_PATH_WIDE2, APRS_PATH_WIDE2_2, APRS_PATH_COUNT,
} aprs_path_t;

typedef enum { APRS_VIA_RF, APRS_VIA_DMR, APRS_VIA_BOTH, APRS_VIA_COUNT } aprs_via_t;

typedef struct {
	bool tx_on;		// automatic beacons (manual "send now" works without)
	uint8_t region;		// aprs_region_t
	uint32_t freq_hz;	// APRS_REGION_CUSTOM's frequency
	bool narrow;		// 12.5 kHz on the APRS frequency
	uint8_t ssid;
	char sym_table, sym_code;
	uint8_t path;		// aprs_path_t
	bool compressed;
	bool messaging;		// we take messages
	uint16_t interval_s;	// 0 = none
	bool smart;
	uint16_t distance_m;	// 0 = off
	bool after_ptt;
	bool boot;
	uint8_t level;		// AFSK level 0-100
	uint8_t power;		// RF power: 0 = the radio's current level (as for PTT), n = the board's level n - 1
	uint8_t txdelay;	// 10 ms units
	uint8_t via;		// aprs_via_t
	bool dmr_udt;		// ETSI UDT location, else Motorola LRRP
	uint32_t dmr_dst;	// destination ID (private call)
	bool kiss;		// KISS TNC on the host port
	bool to_is;		// our beacons to APRS-IS through the host helper
	bool rx_on;		// receive on the APRS frequency (boards with a receive path)
	bool igate;		// RF -> APRS-IS
	bool igate_tx;		// APRS-IS -> RF
	uint8_t digi;		// aprs_digi_mode_t
	bool mute;		// the speaker stays off on the APRS frequency in FM; decoding goes on, Monitor plays it
	bool packet;		// KISS mode Packet (with kiss, CONFIG_PACKET_TNC; aprs.md 9.2): any frame on the selected channel
} aprs_cfg_t;	// where our position comes from and its ambiguity: the position service's settings (position.h)

void aprs_cfg_default(aprs_cfg_t *c);
// The APRS frequency c selects (0 = none)
uint32_t aprs_cfg_freq(const aprs_cfg_t *c);
// Frequency of a region (0 for APRS_REGION_CUSTOM)
uint32_t aprs_region_hz(uint8_t region);
const char *aprs_region_name(uint8_t region);
// In a 2 m, 1.25 m or 70 cm amateur band
bool aprs_amateur_hz(uint32_t hz);
// A plausible amateur callsign (letters and digits, 3-6 characters, a digit after the first character, not N0CALL)
bool aprs_callsign_ok(const char *call);

// Why nothing can be sent now (aprs_view_t.block)
typedef enum {
	APRS_OK, APRS_NO_CALL, APRS_NO_FREQ, APRS_NOT_AMATEUR, APRS_NO_POSITION, APRS_NO_AFSK, APRS_BUSY,
	// Packet mode (aprs.md 9.2): the selected channel isn't FM, a scan or dual watch runs (the host's frames,
	// aprs_view_t.pk_block), and APRS's own packets held while packet mode is on (block)
	APRS_NOT_FM, APRS_SCANNING, APRS_PACKET,
} aprs_block_t;

typedef struct {
	char call[AX25_CALL_LEN + 4];	// "Q0TST-7", "" = none
	uint8_t block;		// aprs_block_t for RF
	uint32_t freq_hz;
	uint8_t pos_src;	// position_src_t in use
	bool pos_valid;
	int32_t lat, lon;
	uint16_t speed_kmh;	// 0xFFFF unknown
	uint16_t course;	// 0xFFFF unknown
	uint32_t pos_age_s;
	uint16_t next_s;	// to the next time based beacon, 0xFFFF none
	uint8_t last_why;	// aprs_why_t of the last beacon
	uint32_t last_ms;	// when (0 = none yet)
	// From the packet layer (packet_view_t), APRS's and the TNC's together
	uint32_t rf_sent, rf_failed, rf_busy;	// RF transmissions done, failed, given up on a busy channel
	uint8_t rf_fail;	// packet_tx_result_t of the last failed one (PACKET_TX_SENT: none yet)
	uint32_t dmr_sent, dmr_failed;
	uint32_t rx_frames, rx_bad;	// frames decoded, rejected (RX builds)
	uint32_t host_in, host_out, host_dropped;	// KISS frames from / to the host, host frames refused
	uint32_t txq_dropped;	// frames the full RF transmit queue refused (any source; a message waits instead)
	uint32_t igated, is_to_rf, digi_sent;
	uint8_t stations, messages, unread;
	bool rf_active;		// a transmission is under way (on the APRS frequency, or the channel in packet mode)
	bool msg_pending;	// our message waiting for its ack / its next try
	uint8_t msg_tries;
	bool msg_acked;
	bool packet;		// packet mode is on (packet.md 5): KISS on with the Packet mode, CONFIG_PACKET_TNC
	uint8_t pk_block;	// aprs_block_t for the host's frames in packet mode (the selected channel)
	uint32_t pk_hz;		// packet mode: the selected channel's frequency, where packets go (not the APRS frequency)
	uint32_t duty_holds;	// packet transmissions held back by the duty cycle
	char last_info[48];	// the information field of our last beacon (truncated)
	uint32_t serial;	// bumped on every change worth a redraw
#if CONFIG_APRS_RX
	uint32_t msg_serial;		// bumped on each new (non-dup) inbound message addressed to us
	uint32_t last_msg_ms;		// hal_millis() when the newest such message arrived (0 = none yet)
	char last_msg_from[AX25_CALL_LEN + 4];	// who sent it
#endif
} aprs_view_t;

// Widest members first and the flags in bits: no padding (APRS_STATIONS of them live in aprs_s)
typedef struct {
	uint32_t heard_ms;
	int32_t lat, lon;
	uint32_t pos_ms;	// when the position was heard (heard_ms moves on with every packet; the position only with one)
	uint16_t course, speed_kn;
	uint16_t count;
	char call[AX25_CALL_LEN + 4];	// with SSID
	char sym_table, sym_code;
	uint8_t type;		// aprs_type_t of the last packet
	bool direct : 1;	// heard without a digipeater
	bool has_pos : 1;
	char text[24];		// comment / status (truncated)
} aprs_station_t;

typedef struct {
	char from[AX25_CALL_LEN + 4];
	char text[68];
	char msgno[6];
	uint32_t ms;
	bool read;
} aprs_msg_t;

// --- The radio task ---

typedef struct {
	bool on_dmr;		// the channel is DMR with the call stack running (digital positions can go out); with dual
				// watch, only while the receiver is on the selected channel
	uint32_t own_dmr_id;
} aprs_radio_t;

// Start-up (radio_sm_init), after the settings are loaded
void aprs_init(uint32_t now_ms);
// Every radio poll
void aprs_tick(const aprs_radio_t *r, uint32_t now_ms);
// Our own transmission (PTT, not APRS) ended: the "after PTT" trigger
void aprs_ptt_end(uint32_t now_ms);
// The settings changed underneath (RREQ_RELOAD): read them again
void aprs_reload(void);


#if CONFIG_APRS_RX
// A DMR caller's position (ETSI GPS Info) for the station list: named by its alias's callsign, else its DMR ID.
// Any task. Not gated or sent anywhere: the list only
void aprs_dmr_heard(uint32_t id, const char *alias, int32_t lat, int32_t lon, uint32_t now_ms);
// The same for a YSF caller's position, by its callsign ("N1ABC/P", "N1ABC-7": what is before the sign). One that is
// no callsign is left out
void aprs_ysf_heard(const char *src, int32_t lat, int32_t lon, uint32_t now_ms);
#endif

// --- Any task ---

void aprs_set_lock(void (*lock)(void), void (*unlock)(void));
void aprs_get_view(aprs_view_t *v);
void aprs_get_cfg(aprs_cfg_t *c);
// Settings in effect now and saved (core/settings)
void aprs_set_cfg(const aprs_cfg_t *c, uint32_t now_ms);
#if CONFIG_APRS && CONFIG_DMR
// Before aprs_set_cfg with another dmr_dst: writes the codeplug's key of it. False: the change must be refused, as the
// key is there and couldn't be written (codeplug_keys_store) or a detour holds the settings
bool aprs_dst_store(const aprs_cfg_t *was, const aprs_cfg_t *now);
// The start-up task, once the settings and the codeplug are loaded and before the radio core starts
void aprs_dst_publish(void);
#endif
// "Send now": a position beacon at once (on the configured paths)
bool aprs_send_now(void);
// Message options. Position appends a coordinate snapshot to the text; ACK adds a message number and retries.
#define APRS_MSG_ACK		0x01u
#define APRS_MSG_POSITION	0x02u
#if CONFIG_APRS_RX
uint8_t aprs_station_count(void);
bool aprs_station(uint8_t i, aprs_station_t *out);	// 0 = most recent
bool aprs_station_find(const char *call, aprs_station_t *out);	// exact callsign, one locked copy
uint8_t aprs_msg_count(void);
bool aprs_msg(uint8_t i, aprs_msg_t *out);		// 0 = newest; marks it read
bool aprs_msg_peek(uint8_t i, aprs_msg_t *out);	// leaves unread state alone
bool aprs_msg_delete(uint8_t i);
#endif

// --- The host link (aprs_host.c) ---

// The KISS setting is on: the host port is APRS's (KISS frames with the AX.25 half, NMEA positions in any build)
bool aprs_host_enabled(void);

// --- Calls into the AX.25 half (aprs_ax25.c, CONFIG_APRS_AFSK) that callers outside it use. Built without it they
// answer "nothing there", so a caller needs no switch of its own ---
#if CONFIG_APRS_AFSK
const char *aprs_path_text(uint8_t path);
// A storage job (it writes flash; not the radio or UI task): our path, SSID and frequency into the codeplug's APRS
// record 1, so the CPS reads what the radio uses. False when there is no such record or the write failed
bool aprs_to_codeplug(void);
// The level an RF transmission keys at: APRS's own setting (aprs_cfg_t.power: n = the board's level n - 1, capped at
// its highest) or, with none (0), the radio's current level
uint8_t aprs_tx_power(uint8_t current);
// The APRS frequency while its audio is muted (aprs_cfg_t mute), else 0 (radio task)
uint32_t aprs_mute_hz(void);
// A status packet (">text")
bool aprs_send_status(const char *text);
// A message with acks and retries; false when one is still waiting or the text is unusable
bool aprs_send_message(const char *to, const char *text);
bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags);
// RAM-only override for bench tests (debug link): the callsign ("" = back to the settings / codeplug)
void aprs_set_test_call(const char *call);
// A KISS data frame (AX.25 without FCS) from the host in APRS mode: checked (a UI frame, our callsign as the source,
// the rate limit, APRS's own checks) and sent on the APRS frequency. Packet mode's go to packet_tnc_frame
bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// An APRS-IS line from the host helper (KISS SetHardware 'G')
void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms);
#else
static inline bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)frame;
	(void)n;
	(void)now_ms;
	return false;
}
static inline void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms) { (void)line; (void)n; (void)now_ms; }
static inline const char *aprs_path_text(uint8_t path) { (void)path; return ""; }
static inline bool aprs_to_codeplug(void) { return false; }
static inline uint8_t aprs_tx_power(uint8_t current) { return current; }
static inline uint32_t aprs_mute_hz(void) { return 0u; }
static inline bool aprs_send_status(const char *text) { (void)text; return false; }
static inline bool aprs_send_message(const char *to, const char *text) { (void)to; (void)text; return false; }
static inline bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags)
{
	(void)to;
	(void)text;
	(void)flags;
	return false;
}
static inline void aprs_set_test_call(const char *call) { (void)call; }
#endif

#endif
