// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The USB debug link (docs/spec/debuglink.md): framed commands on the host port, beside the MMDVM hotspot and the CPS
// protocol (core/hostlink), for bench automation: version, diagnostics and counters, the radio view as key=value
// text, screenshots, key and PTT injection, radio requests, a log ring. CONFIG_DEBUGLINK.
#ifndef DEBUGLINK_H
#define DEBUGLINK_H

#include <stdbool.h>
#include <stdint.h>
#include "app/task_stack.h"
#include "debuglink/dl_fmt.h"
#include "hal_vocoder.h"
#include "radio/radio.h"

// Register with the host link as its side protocol (hostlink_start calls it)
void debuglink_start(void);

// --- The radio view as key=value text (debuglink_view.c), in sections so each fits one reply ---

// The view sections, one table: X(id, number, name). A host asks for a section by its number (GET_VIEW,
// docs/spec/debuglink.md 3.7), so a number never moves or comes back with another meaning: a new section takes the
// next number. Every section is in every build; one whose feature isn't built answers its built=0 key. The
// numbers must run 0..DL_VIEW_COUNT-1 without a gap (checked below; a number used twice is an override-init
// warning), and tests/hil/test_view_sections.py pins them and checks tools/rfoundry_debug.py
#define DL_VIEW_TABLE(X) \
	X(CORE, 0, "core")		/* state, channel position, squelch, RSSI, power, TX timer */ \
	X(CHANNEL, 1, "channel")	/* the channel / VFO settings in effect */ \
	X(DMR, 2, "dmr")		/* the DMR call view (debuglink_view_dmr.c) */ \
	X(DMR_CALL, 3, "dmr_call")	/* the current and the last DMR call (debuglink_view_dmr.c) */ \
	X(DMR_STATS, 4, "dmr_stats")	/* the DMR voice path counters: call stack, AMBE voice (debuglink_view_dmr.c) */ \
	X(HOTSPOT, 5, "hotspot")	/* the host link mode and the hotspot engine */ \
	X(LINK, 6, "link")		/* input and debug link state */ \
	X(FEATURES, 7, "features")	/* scan, FM extras, battery, beeps (debuglink_view_radio.c) */ \
	X(DMR_DATA, 8, "dmr_data")	/* the DMR data service: state, settings, counters (debuglink_dmr_data.c) */ \
	X(STORAGE, 9, "storage")	/* settings store, flash journal, codeplug */ \
	X(DMR_EXT, 10, "dmr_ext")	/* DMR emergency, ETSI short data, the hotspot CW ID (debuglink_view_ext.c) */ \
	X(DMR_DATA_STATS, 11, "dmr_data_stats")	/* the DMR data service counters (debuglink_dmr_data.c; split from dmr_data for the reply size) */ \
	X(ROAM, 12, "roam")		/* DMR repeater roaming: state, sites, counters, settings (debuglink_view_roam.c) */ \
	X(APRS, 13, "aprs")		/* APRS: callsign, block reason, position, next beacon, counters (debuglink_aprs.c) */ \
	X(APRS_SET, 14, "aprs_set")	/* the APRS settings (debuglink_aprs.c; split from aprs for the reply size) */ \
	X(DMR_IP, 15, "dmr_ip")		/* IP packets over DMR: compression, confirmed delivery, their counters (debuglink_dmr_data.c) */ \
	X(NET, 16, "net")		/* the radio's own TCP and its services (debuglink_view_net.c) */ \
	X(SNMP, 17, "snmp")		/* the SNMP agent: settings and counters (debuglink_snmp.c) */ \
	X(USRP, 18, "usrp")		/* USRP voice over UDP and the shared PCM stream (core/usbaudio/usrp_net.c) */ \
	X(SFR, 19, "sfr")		/* the MMDVM hotspot's SFR mode (was in DL_VIEW_HOTSPOT until view version 2) */ \
	X(TASKS, 20, "tasks")		/* every task's least free stack (debuglink_view_tasks.c) */ \
	X(CRASH, 21, "crash")		/* the crash log's record from before this start (debuglink_crash.c) */ \
	X(WATCHDOG, 22, "watchdog")	/* the hardware watchdog: timeout, feeds, longest idle gap, raw registers (debuglink_watchdog.c) */ \
	X(RESET, 23, "reset")		/* why this start happened: the crash log's restart cause (debuglink_crash.c) */ \
	X(AIR, 24, "air")		/* the data TX queue, its guard and zone sharing (debuglink_view_air.c) */ \
	X(NET_SVC, 25, "net_svc")	/* mDNS and TFTP (were in DL_VIEW_NET until view version 4) */ \
	X(NET_LINK, 26, "net_link")	/* the MTUs and the PPP link (PPP was in DL_VIEW_HOTSPOT until view version 4) */ \
	X(CPS, 27, "cps")		/* the CPS shims' counters (were in DL_VIEW_STORAGE until view version 5) */ \
	X(BOARD, 28, "board")		/* the board's own keys (board.view_line): pins, ADC, clock, flash, calibration */ \
	X(AUDIO, 29, "audio")		/* the beeps' speaker route: stream, lead-in, amplifier hang */ \
	X(T3, 30, "t3")			/* a Tier III trunked system: engine state, call, access, counters (debuglink_t3.c) */ \
	X(T3_SVC, 31, "t3_svc")		/* its services: polls, stun, power save, DGNA (its own section: t3 fills a reply) */ \
	X(T3_ROAM, 32, "t3_roam")	/* its roaming: level, adjacent sites, Vote Now */ \
	X(VOICE_CAP, 33, "voice_cap")	/* the voice frames captured (RADIO op 41) */ \
	X(T3_MSG, 34, "t3_msg")		/* Tier III: the last status, short data, caller number, supplementary data heard */ \
	X(T3_RA, 35, "t3_ra")		/* Tier III: random access bursts and their answers, the TX to RX turnaround */ \
	X(P25, 36, "p25")		/* P25 on the channel: the call, settings, engine and voice counters (debuglink_view_p25.c) */ \
	X(P25_TRUNK, 37, "p25_trunk")	/* a trunked P25 channel's follower: system, channels, call followed, counters (the same file) */ \
	X(NXDN, 38, "nxdn")		/* NXDN on the channel: the call, settings, the provider's fit, engine counters (debuglink_view_nxdn.c) */ \
	X(POWER, 39, "power")		/* the power levels' drives and the DMR PA key-up (were in DL_VIEW_CORE until view version 6) */ \
	X(DMRIP, 40, "dmrip")		/* the debug link over the air: its counters and the detour (debuglink_dmrip.c) */ \
	X(SENSORS, 41, "sensors")	/* the temperature sensors and the fan (core/app/temp.c) */ \
	X(YSF, 42, "ysf")		/* YSF on the channel: the call, our callsign and radio ID, DG-IDs, engine counters (debuglink_view_ysf.c) */ \
	X(YSF_RX, 43, "ysf_rx")	/* ... its voice paths (VW) and the soft modem's receive options (the same file) */ \
	X(YSF_ROOMS, 44, "ysf_rooms")	/* ... its rooms: what was asked, the node's reply (the same file) */ \
	X(BT, 45, "bt")			/* the Bluetooth module: state, links, the raw log of its lines (debuglink_bt.c) */ \
	X(FOTA, 46, "fota")		/* FOTA updates: the record, the transfer, the verification (debuglink_fota.c) */ \
	X(APRS_RX, 47, "aprs_rx")	/* the APRS receiver and the newest message (were in DL_VIEW_APRS until view version 8) */ \
	X(DMR_MODEM, 48, "dmr_modem")	/* the DMR modem's health and the last over's mic content (in DL_VIEW_DMR until view version 9) */ \
	X(P25_P2, 49, "p25_p2")	/* the P25 Phase 2 slot receiver's counters (in DL_VIEW_P25_TRUNK until view version 9) */ \
	X(RADIO_SET, 50, "radio_set")	/* the radio settings (in DL_VIEW_FEATURES until view version 9) */ \
	X(NET_TCP, 51, "net_tcp")	/* the TCP and network link counters (in DL_VIEW_NET until view version 9) */ \
	X(BOARD_MORE, 52, "board_more")	/* the board's own keys past the first DL_BOARD_LINES (in DL_VIEW_BOARD until view version 9) */ \
	X(M17, 53, "m17")		/* M17 on the channel: the call, CAN, BERT counters (debuglink_view_m17.c) */ \
	X(M17_CAL, 54, "m17_cal")	/* M17 codec bench calibration and the mic level (debuglink_m17_bench.c) */ \
	X(TASKS_CPU, 55, "tasks_cpu")	/* task run-time counters and window shares, CONFIG_TASK_CPU (debuglink_view_tasks.c) */ \
	X(M17_RX, 56, "m17_rx")		/* M17 voice receive FEC: Viterbi corrections, LICH failures, LSFs (debuglink_view_m17_rx.c) */ \
	X(M17_VOICE, 57, "m17_voice")	/* M17 voice receive counters: codec frames decoded, lost, skipped (the same file) */

typedef enum {
#define DL_VIEW_ID(id, n, name)	DL_VIEW_##id = (n),
	DL_VIEW_TABLE(DL_VIEW_ID)
#undef DL_VIEW_ID
} dl_view_t;
#define DL_VIEW_ONE(id, n, name)	+ 1
enum { DL_VIEW_COUNT = 0 DL_VIEW_TABLE(DL_VIEW_ONE) };
#undef DL_VIEW_ONE
#define DL_VIEW_IN_RANGE(id, n, name)	_Static_assert((n) < DL_VIEW_COUNT, "view section " name ": a gap in the numbers");
DL_VIEW_TABLE(DL_VIEW_IN_RANGE)
#undef DL_VIEW_IN_RANGE
#define DL_VIEW_VERSION		10	// bumped when a key changes meaning or goes away (new keys don't bump it)

// Render one section of v into t. Every section starts with "section=<name>"
void debuglink_view_section(uint8_t section, const radio_view_t *v, dl_text_t *t);
// A section's name ("core", ...), NULL past the last
const char *debuglink_view_name(uint8_t section);

// The DMR sections (part 0: DL_VIEW_DMR, 1: DL_VIEW_DMR_CALL, 2: DL_VIEW_DMR_STATS, 3: DL_VIEW_DMR_MODEM), in their
// own file so the DMR integration can change them without touching the rest; built without DMR they say "dmr.built=0"
void debuglink_view_dmr(uint8_t part, const radio_view_t *v, dl_text_t *t);
// The DMR voice path counters as diagnostics lines (call stack, AMBE voice): line i < DL_DMR_DIAG_LINES
#define DL_DMR_DIAG_LINES	4
bool debuglink_dmr_diag_line(uint8_t i, char *buf, uint8_t len);
// Zero the call stack's and the AMBE voice counters
void debuglink_dmr_reset(void);

// The radio features (debuglink_view_radio.c): the "features" section, and the RADIO operations for scan, beeps, the
// tone burst, one setting, roaming, vibration, volume, the DMR voice test signal, DTMF keys, the test TX limit, the PA
// drive, the DMR PA key-up constants, the VFO's SFR role, the P25, NXDN and YSF settings, the over-temperature test
// value (DL_OP_*;
// returns a DL_ST_* status)
void debuglink_view_radio(const radio_view_t *v, dl_text_t *t);
void debuglink_view_radio_set(dl_text_t *t);	// the radio_set section
void debuglink_view_audio(dl_text_t *t);
void debuglink_view_voice_cap(dl_text_t *t);	// the voice_cap section ("vcap.built=0" without capture)
// The p25 section (debuglink_view_p25.c; "p25.built=0" without CONFIG_P25) and its counter reset
void debuglink_view_p25(const radio_view_t *v, dl_text_t *t);
// The p25_trunk section ("p25t.built=0" without CONFIG_P25_TRUNK)
void debuglink_view_p25_trunk(dl_text_t *t);
// The p25_p2 section ("p25t.p2_built=0" without CONFIG_P25_PHASE2)
void debuglink_view_p25_p2(dl_text_t *t);
void debuglink_p25_reset(void);
// The nxdn section (debuglink_view_nxdn.c; "nxdn.built=0" without CONFIG_NXDN) and its counter reset
void debuglink_view_nxdn(const radio_view_t *v, dl_text_t *t);
void debuglink_nxdn_reset(void);
// The m17 section (debuglink_view_m17.c; "m17.built=0" without CONFIG_M17) and its counter reset
void debuglink_view_m17(const radio_view_t *v, dl_text_t *t);
void debuglink_m17_reset(void);
// The m17_rx section (debuglink_view_m17_rx.c; "m17_rx.built=0" without CONFIG_M17_VOICE)
void debuglink_view_m17_rx(dl_text_t *t);
// The m17_voice section (the same file; "m17_voice.built=0" without CONFIG_M17_VOICE)
void debuglink_view_m17_voice(dl_text_t *t);
// The ysf sections (debuglink_view_ysf.c; "ysf.built=0" without CONFIG_YSF) and their counter reset
void debuglink_view_ysf(const radio_view_t *v, dl_text_t *t);
void debuglink_view_ysf_rx(dl_text_t *t);
void debuglink_view_ysf_rooms(dl_text_t *t);
void debuglink_ysf_reset(void);
void debuglink_view_keys(dl_text_t *t);
// RADIO operations (DL_CMD_RADIO, first payload byte; docs/spec/debuglink.md 3.6): 1-19, 25, 27, 28 in debuglink.c,
// the rest in debuglink_view_radio.c
enum {
	DL_OP_CHANNEL_STEP = 1, DL_OP_ZONE_POS, DL_OP_ZONE, DL_OP_VFO, DL_OP_VFO_SET, DL_OP_VFO_STEP, DL_OP_POWER,
	DL_OP_SQUELCH, DL_OP_BANDWIDTH, DL_OP_TONE, DL_OP_MONITOR, DL_OP_CLEAR_TEMP, DL_OP_REPLY_CANCEL, DL_OP_HOTSPOT_EXIT,
	DL_OP_DMR_TARGET, DL_OP_DMR_CONTACT, DL_OP_DMR_CALL_BACK, DL_OP_DMR_TARGET_CLEAR, DL_OP_DMR_PRIVACY,
	DL_OP_USB_NETWORK = 25,
	DL_OP_USB_NET_SETTINGS = 27,	// flags u8, link IP u32 (stored; docs/spec/usb-network.md 5)
	DL_OP_PPP = 28,			// on u8: PPP on the serial host port (docs/spec/ppp.md; CONFIG_NET_PPP builds)
};
// SETTING ids outside radio_settings_t (debuglink_view_radio.c)
#define DL_SETTING_MIC_GAIN	29u	// the mic gain step (radio/mic_gain.h), RAM only
#define DL_SETTING_ENC_OPTIONS	31u	// the vocoder's encode options (VOCODER_OPT_*), RAM only
#define DL_SETTING_ZS_OFFERS	32u	// zone share offers (zone_share_api.h), RAM only
#define DL_SETTING_REF_TRIM	35u	// the reference trim, ppb two's complement (radio/ref_trim.h), RAM only
#define DL_SETTING_TONES_OFF	36u	// Settings > Sound tones (radio_settings_t.tones_off)
#define DL_SETTING_GPS		37u	// Settings > Location > GPS (settings_t.gps, board_t.gps)
#define DL_SETTING_BRIGHTNESS	38u	// the backlight brightness over the stored one, RAM only (ui_brightness_override)
#define DL_SETTING_HANDSET_SPK	39u	// the hand mic speaker on (radio/speaker_out.h), RAM only: the user's setting stays
#define DL_SETTING_VOICE_COPY	40u	// the DMR frames a modem with its own vocoder plays, counted too, RAM only
#define DL_SETTING_SIG_FM_BEGIN	41u	// Settings > Signaling tones, FM transmission start: where it sounds (sig_out_t)
enum {
	DL_OP_SCAN = 20, DL_OP_SCAN_VFO = 21, DL_OP_BEEP = 22, DL_OP_TONE_BURST = 23, DL_OP_SETTING = 24,
	DL_OP_ROAM = 26, DL_OP_VIBRATE = 29, DL_OP_VOLUME = 30, DL_OP_DMR_FIELDS = 31, DL_OP_VFO_COPY = 32,
	DL_OP_VOICE_TEST = 33,
	DL_OP_DTMF = 34,
	DL_OP_TX_LIMIT = 35,
	DL_OP_TX_DRIVE = 36,
	DL_OP_PA_KEYUP = 37,
	DL_OP_VFO_SFR = 38,
	DL_OP_PA_SWEEP = 39,
	DL_OP_PA_KEYRUN = 40,
	DL_OP_VOICE_CAPTURE = 41,
	DL_OP_P25 = 42,
	DL_OP_NXDN = 43,
	DL_OP_DMR_FOCUS = 44,	// target u32: the focused row's target, which PTT calls once (dmr-voice.md)
	DL_OP_YSF = 45,
	DL_OP_M17 = 46,
	DL_OP_THERMAL_TEST = 47,
};
uint8_t debuglink_radio_feature_op(uint8_t op, const uint8_t *args, uint16_t len);
// After a reply: the host port's reattach a PA key run asked for (PA_KEYRUN_FLAG_REATTACH); else a no-op
void debuglink_keyrun_service(void);
// RADIO ops the dispatcher hands to debuglink_radio_feature_op: a new DL_OP_* goes here too
static inline bool debuglink_is_feature_op(uint8_t op)
{
	return (op >= DL_OP_SCAN && op <= DL_OP_SETTING) || op == DL_OP_ROAM || op == DL_OP_VIBRATE || op == DL_OP_VOLUME ||
	       op == DL_OP_DMR_FIELDS || op == DL_OP_VFO_COPY || op == DL_OP_VOICE_TEST || op == DL_OP_DTMF ||
	       op == DL_OP_TX_LIMIT || op == DL_OP_TX_DRIVE || op == DL_OP_PA_KEYUP || op == DL_OP_VFO_SFR ||
	       op == DL_OP_PA_SWEEP || op == DL_OP_PA_KEYRUN || op == DL_OP_VOICE_CAPTURE ||
	       op == DL_OP_P25 || op == DL_OP_NXDN || op == DL_OP_DMR_FOCUS || op == DL_OP_YSF || op == DL_OP_M17 ||
	       op == DL_OP_THERMAL_TEST;
}
// VERSION's codec= for a vocoder (hal_vocoder_id; the name the host tests use); the board's is board_codec_id()
static inline const char *debuglink_codec_id(const hal_vocoder_t *v)
{
	return hal_vocoder_id(v);
}
// The DMR data service (debuglink_dmr_data.c): the dmr_data view section, the DMR_DATA command (docs/spec/debuglink.md
// 3.12) and its counter reset. Built without CONFIG_DMR_DATA_CORE: "data.built=0", the command answers unavailable
void debuglink_view_dmr_data(uint8_t part, dl_text_t *t);	// part 0: state and settings, 1: counters, 2: IP packets
size_t debuglink_cmd_dmr_data(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_dmr_data_reset(void);
// The audio probe (debuglink_audio_probe.c, docs/spec/debuglink.md 3.14): built without CONFIG_AUDIO_PROBE it answers
// unavailable
size_t debuglink_cmd_audio_probe(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// Satellite TLE transaction protocol (debuglink_satellite.c); unavailable without CONFIG_SATELLITE_TLE
size_t debuglink_cmd_satellite(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// The dmr_ext section (debuglink_view_ext.c): emergency state, alert and settings, the ETSI data counters, CW ID
void debuglink_view_dmr_ext(dl_text_t *t);
// The roam section (debuglink_view_roam.c); built without CONFIG_DMR_ROAMING it says "roam.built=0"
void debuglink_view_roam(const radio_view_t *v, dl_text_t *t);
// APRS (debuglink_aprs.c): the aprs section and the APRS command; without CONFIG_APRS "aprs.built=0" / unavailable
void debuglink_view_aprs(uint8_t part, dl_text_t *t);	// part 0: state and counters, 1: settings, 2: receiver
size_t debuglink_cmd_aprs(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// The position service (debuglink_position.c): the pos keys of the aprs sections, and its part of the APRS command
// (the position settings' fields, NMEA as from the host). True: the request was its own, *st the answer
void debuglink_view_position(uint8_t part, dl_text_t *t);
bool debuglink_cmd_position(const uint8_t *req, uint16_t len, uint8_t *st);

// The net section (debuglink_view_net.c); built without any of the radio's own services (CONFIG_NET_LOCAL) it says "net.built=0"
void debuglink_view_net(dl_text_t *t);
// The net_tcp section ("net_tcp.built=0" without CONFIG_NET_LOCAL)
void debuglink_view_net_tcp(dl_text_t *t);
// The net_svc section (debuglink_view_net.c): mDNS and TFTP; "net_svc.built=0" without either
void debuglink_view_net_svc(dl_text_t *t);
// The air section (debuglink_view_air.c): "airq.built=0" / "zs.built=0" without the air queue / zone sharing
void debuglink_view_air(dl_text_t *t);
// The SNMP agent (debuglink_snmp.c): the snmp section and the SNMP command; without CONFIG_SNMP "snmp.built=0" /
// unavailable
void debuglink_view_snmp(dl_text_t *t);
size_t debuglink_cmd_snmp(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
#if CONFIG_DEBUGLINK_DMRIP
// The debug link over the air (debuglink_dmrip.c, docs/spec/debuglink.md 7): the dmrip section, DL_CMD_DETOUR and
// DL_CMD_DMRIP, and the host link task's hooks. Without the switch none of them is built: the commands are unknown and
// the section says "dmrip.built=0"
void debuglink_view_dmrip(dl_text_t *t);
size_t debuglink_cmd_detour(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
size_t debuglink_cmd_dmrip(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_dmrip_init(void);
void debuglink_dmrip_poll(uint32_t now_ms);
// A datagram over the air to our own DMR ID and address on DL_DMRIP_PORT (radio task, the gateway's air port table): copied,
// answered later from debuglink_dmrip_poll to src_id at src_ip (dl_dmrip_reply_ip)
void debuglink_dmrip_air(uint32_t src_id, uint32_t src_ip, uint16_t src_port, const uint8_t *p, int len);
// One request through the debug link's dispatcher, as from the cable (the over-the-air transport checks first), but not
// counted as a host port frame: the port's owner and the link watch (LINK_HOLD) follow the cable only
size_t debuglink_dispatch(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// The reply buffer (DL_HDR + DL_REPLY_MAX + 2 bytes) the cable's replies are framed in, shared by the over-the-air
// transport, and its generation: it changes whenever the cable used the buffer
uint8_t *debuglink_reply_buffer(void);
uint32_t debuglink_reply_gen(void);
#endif
// The tasks section (debuglink_view_tasks.c): each task's least free stack in bytes. The formatting takes the table
// apart from the snapshot (task_stack_snapshot) so the host tests can feed it
void debuglink_view_tasks(dl_text_t *t);
void debuglink_view_tasks_format(const task_stack_t *ts, unsigned n, unsigned untracked, dl_text_t *t);
#if CONFIG_TASK_CPU
void debuglink_view_tasks_cpu(dl_text_t *t);
#endif

#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
// The split duplex command SPLIT and its view text (debuglink_split.c, docs/spec/debuglink.md 3.15)
size_t debuglink_cmd_split(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_view_split(dl_text_t *t);
#endif

// The crash log (debuglink_crash.c, docs/spec/debuglink.md 3.19): the crash section, DL_CMD_CRASH and the service hook
// that crashes on purpose after the reply has gone out. Without CONFIG_CRASH_LOG: "crash.built=0", unavailable, empty
void debuglink_view_crash(dl_text_t *t);
void debuglink_view_reset(dl_text_t *t);	// the reset section; "reset.built=0" without CONFIG_CRASH_LOG
size_t debuglink_cmd_crash(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_crash_service(void);

// The second receiver's SoC (debuglink_rx2.c, docs/spec/debuglink.md 3.22): DL_CMD_RX2, and the service hook that starts
// the update bridge after the reply has gone out. A board without board.rx2 answers INFO with no flags, the rest
// unavailable
size_t debuglink_cmd_rx2(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_rx2_service(void);

// The DMR ID database (debuglink_iddb.c, docs/spec/debuglink.md 3.23): DL_CMD_IDDB, id u32 -> format, records, found,
// text. Without CONFIG_DMR, unavailable
size_t debuglink_cmd_iddb(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);

// A key of the codeplug settings area (debuglink_cpkv.c, docs/spec/debuglink.md 3.27): DL_CMD_CPKV. Unavailable
// without the DMR data core or Tier III trunking, the features that read keys
size_t debuglink_cmd_cpkv(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);

// A Tier III trunked system (debuglink_t3.c, docs/spec/debuglink.md 3.26): DL_CMD_T3 and the t3 section ("t3.built=0"
// without CONFIG_DMR_TRUNK)
size_t debuglink_cmd_t3(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_view_t3(const radio_view_t *v, dl_text_t *t);
void debuglink_view_t3_svc(const radio_view_t *v, dl_text_t *t);
void debuglink_view_t3_roam(const radio_view_t *v, dl_text_t *t);
void debuglink_view_t3_msg(const radio_view_t *v, dl_text_t *t);
void debuglink_view_t3_ra(const radio_view_t *v, dl_text_t *t);

// The radio transmits: a call, or the hotspot (the gate of REBOOT and CHIP_REG's SoC writes). The debug link task only
bool debuglink_transmitting(void);

// One register of an RF chip (board.chip_reg) or of the SoC (board.system->reg), read or written for bench work
// (debuglink_chipreg.c, docs/spec/debuglink.md 3.24). Without the hook, unavailable
size_t debuglink_cmd_chip_reg(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);

// The hardware watchdog (debuglink_watchdog.c, docs/spec/debuglink.md 3.21): the watchdog section, DL_CMD_WATCHDOG's
// bench tests and the service hook that starts them after the reply
void debuglink_view_watchdog(dl_text_t *t);
size_t debuglink_cmd_watchdog(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_watchdog_service(void);
// The board's hardware options (debuglink_hwopt.c, docs/spec/debuglink.md 3.25, hal_hwopt.h): DL_CMD_HWOPT
size_t debuglink_cmd_hwopt(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// DL_CMD_SUPPORT: the support info (debuglink_support.c, CONFIG_SUPPORT_INFO)
size_t debuglink_cmd_support(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
// The Bluetooth module's bring-up (debuglink_bt.c, docs/spec/debuglink.md 3.32): DL_CMD_BT, and the raw log from line
// number from on for the bt section (CONFIG_BT_HOSTLINK)
size_t debuglink_cmd_bt(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_bt_raw(dl_text_t *t, uint32_t from);

// FOTA updates (debuglink_fota.c, docs/spec/debuglink.md 3.33, docs/spec/fota.md 7): DL_CMD_FOTA hands the request to
// the transfer engine (core/fota/fota_xfer.c); the fota section; the service hook the host link task calls every pass
// (the confirm of a new app). Without CONFIG_FOTA: unknown command, "fota.built=0", no-op
size_t debuglink_cmd_fota(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap);
void debuglink_view_fota(dl_text_t *t);
void debuglink_fota_service(uint32_t now_ms);
// The restart after this reply, as REBOOT normal with the token (the chip UID's low word): 0 when it will come, else
// the refusal (DL_REBOOT_*). For the FOTA install
uint8_t debuglink_restart_after_reply(uint32_t token);
// Undoes debuglink_restart_after_reply before its reply goes out
void debuglink_restart_cancel(void);
// A request that came through the network stack (the web control's /ws, which runs in the host link task): the
// restart it armed waits without blocking, so the reply leaves first; the poll restarts once the delay is over
void debuglink_restart_later(uint32_t now_ms);
void debuglink_restart_poll(uint32_t now_ms);

// The debug link's own counters: frames answered, bad CRC, too long, timed out (debuglink.c)
#define DL_LINK_COUNTERS	4
void debuglink_link_counters(uint32_t out[DL_LINK_COUNTERS]);

#endif
