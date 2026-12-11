// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The debug link's commands and their operations (docs/spec/debuglink.md 3). The framing, the reply status and the
// commands the stub entry shares (PING, VERSION, STUB) are in dl_frame.h.
#ifndef DEBUGLINK_PROTO_H
#define DEBUGLINK_PROTO_H

#include "debuglink/dl_frame.h"

// Commands
enum {
	// 0x01 PING, 0x02 VERSION: dl_frame.h (the stub entry answers them without the debug link)
	DL_CMD_GET_DIAG		= 0x03,
	DL_CMD_RESET_COUNTERS	= 0x04,
	DL_CMD_SCREENSHOT	= 0x05,
	DL_CMD_KEY		= 0x06,
	DL_CMD_PTT		= 0x07,
	DL_CMD_GET_LOG		= 0x08,
	DL_CMD_GET_VIEW		= 0x09,
	DL_CMD_RADIO		= 0x0A,
	DL_CMD_INFO_CHIP	= 0x0B,
	DL_CMD_READ_MEM		= 0x0C,
	DL_CMD_REBOOT		= 0x0D,
	DL_CMD_DMR_DATA		= 0x0E,	// DMR data service requests (debuglink_dmr_data.c)
	DL_CMD_STORAGE		= 0x0F,	// the settings / journal region: info, SPI flash read, claim (docs/spec/debuglink.md 3.13)
	DL_CMD_AUDIO_PROBE	= 0x10,	// audio chip registers and PCM levels, CONFIG_AUDIO_PROBE (docs/spec/debuglink.md 3.14)
	DL_CMD_SPLIT		= 0x15,	// split duplex (CONFIG_HOTSPOT_SPLIT only; docs/spec/debuglink.md 3.15)
	DL_CMD_APRS		= 0x11,	// APRS: send now, status, message, test call, settings, NMEA (debuglink_aprs.c, 3.16)
	DL_CMD_SNMP		= 0x19,	// the SNMP agent: settings, communities, notification port, test (debuglink_snmp.c, 3.17)
	// 0x1A STUB: dl_frame.h (core/stubentry, CONFIG_STUB_ENTRY, 3.18)
	DL_CMD_CRASH		= 0x1B,	// the crash log: clear, crash on purpose (CONFIG_CRASH_LOG; debuglink_crash.c, 3.19)
	// 0x1C CODEPLUG: dl_frame.h (core/cps/cps_fast.c, CONFIG_CPS_FAST, 3.20)
	DL_CMD_WATCHDOG		= 0x1D,	// the hardware watchdog's bench tests (CONFIG_WATCHDOG; debuglink_watchdog.c, 3.21)
	DL_CMD_RX2		= 0x1E,	// the second receiver's SoC: state, the update bridge, restart (debuglink_rx2.c, 3.22)
	DL_CMD_IDDB		= 0x1F,	// the DMR ID database: its format, records and an ID looked up (debuglink_iddb.c, 3.23)
	DL_CMD_CHIP_REG		= 0x20,	// an RF chip or SoC register read or written (debuglink_chipreg.c, 3.24)
	DL_CMD_HWOPT		= 0x21,	// the board's hardware options: list, set (debuglink_hwopt.c, 3.25)
	DL_CMD_T3		= 0x22,	// a Tier III trunked system: stage, select, leave (debuglink_t3.c, 3.26)
	DL_CMD_CPKV		= 0x23,	// a key of the codeplug settings area: read, write, remove (debuglink_cpkv.c, 3.27)
	DL_CMD_AIR		= 0x24,	// the air interface on the bench: tap, session, RX, TX (CONFIG_AIR_RAW; debuglink_air.c, 3.28)
	DL_CMD_SUPPORT		= 0x25,	// the support info: source, hardware, image hash (CONFIG_SUPPORT_INFO; debuglink_support.c, 3.29)
	DL_CMD_SATELLITE	= 0x26,	// selected satellite TLE records (debuglink_satellite.c; CONFIG_SATELLITE_TLE, 3.30)
	DL_CMD_DETOUR		= 0x27,	// temporary settings a deadline reverts (CONFIG_DEBUGLINK_DMRIP; dl_dmrip.h, 7.4)
	DL_CMD_DMRIP		= 0x28,	// the debug link over the air: status, key (CONFIG_DEBUGLINK_DMRIP; 7.5)
	DL_CMD_LINK_HOLD	= 0x29,	// hold the host port for this client, or let go (docs/spec/debuglink.md 3.31)
	DL_CMD_DSTAR		= 0x2A,	// D-STAR: the flat paths' calibration, test signals, UR, station (CONFIG_DSTAR;
					// debuglink_dstar.c, 3.32)
};

// DL_CMD_DMRIP operations (first payload byte; docs/spec/debuglink.md 7.5)
#define DL_DMRIP_OP_STATUS	0u	// -> port u16, key source u8 (0 none, 1 chip UID, 2 set), counters ( 7.5)
#define DL_DMRIP_OP_KEY		1u	// key[16] (all zero: back to the chip UID's) -> none. Over the cable only

// DL_CMD_T3 operations (first payload byte; docs/spec/debuglink.md 3.26). Little endian
enum {
	DL_T3_RESET = 1,	// the staged system back to empty
	DL_T3_SYSTEM = 2,	// own ID u32, model u8, net u16, category u8, opts u16, cc u8, talk ID u32, talk private u8
	DL_T3_CTRL = 3,		// a control channel: lcn u16, rx Hz u32, tx Hz u32, cc u8 (0xFF: the TSCC's)
	DL_T3_CHAN = 4,		// a channel of the plan, as DL_T3_CTRL
	DL_T3_TG = 5,		// a talkgroup: id u32, flags u8 (1 listen, 2 talk)
	DL_T3_SITE = 6,		// a SITE allowed: u16
	DL_T3_PLAN = 7,		// the fixed plan: base Hz u32, first u16, separation code u8, MS TX low u8, split Hz u32
	DL_T3_START = 8,	// select the staged system
	DL_T3_STOP = 9,		// leave it
	DL_T3_DEREG = 10,	// de-register
	DL_T3_END = 11,		// end the call being followed
	DL_T3_STATUS = 12,	// send a status: to u32, group u8, status u8 (0-126; 127 polls an MS)
	DL_T3_SDATA = 13,	// send short data: to u32, group u8, UDT_Format u8, then 1-46 octets
	DL_T3_AUTH = 14,	// the authentication key K: 16 octets, then the PSN u32 (optional, 0: none); none: no key
	DL_T3_PS = 15,		// power save: PowerSave_RQ u8 (0 off, 1-7), T_Awake ms u16 (0: default)
	DL_T3_DIVERT = 16,	// call diversion: mode u8 (0 clear, 1 set, 2 clear incoming), services u8 (T3_DIV_*), to u32, group u8
	DL_T3_ALS = 17,		// Ambient Listening: to u32 (0: only the timers), emergency u8, T_ALS s u16, T_ALS_E s u16 (0: default)
	DL_T3_INTERRUPT = 18,	// stop the talker in the call followed: end ALS u8 (0: status 125, 1: status 123)
	DL_T3_SDPOLL = 19,	// poll an MS for its short data: to u32, UDT_Format u8, blocks u8 (1-4)
	DL_T3_POLL_REPLY = 20,	// the answer to a poll: UDT_Format u8, then 0-46 octets (none: refused)
	DL_T3_LOAD = 21,	// stage system n u8 of the codeplug (dmr-trunking-codeplug.md), not started
	DL_T3_SUPL = 22,	// supplementary user data offered with each call: UDT_Format u8, then 0-46 octets (none: off)
	DL_T3_DIAL = 23,	// the digits a call through a dialing gateway sends: 0-44 of "0-9*#" (none: off)
};

// DL_CMD_CPKV operations (first payload byte, then the key u16; docs/spec/debuglink.md 3.27)
enum {
	DL_CPKV_GET = 1,	// offset u16 -> length u16, the value from offset
	DL_CPKV_SET = 2,	// offset u16, bytes: offset 0 sets the value, else patches it from offset
	DL_CPKV_REMOVE = 3,
};

// DL_CMD_AIR operations (first payload byte; docs/spec/debuglink.md 3.28). Little endian
enum {
	DL_AIR_OP_STATUS	= 0,	// none -> key=value text
	DL_AIR_OP_TAP_START	= 1,	// bits u8 (8, 16), shift u8 -> rate u32, lo u16, hi u16, counts_per_khz u16, channels u8
	DL_AIR_OP_TAP_READ	= 2,	// none -> seq u32, t_us u32, gaps u32, n u16, samples
	DL_AIR_OP_TAP_STOP	= 3,	// none -> none
	DL_AIR_OP_OPEN		= 4,	// flags u8, profile -> fit u32, tx_chunk_syms u16, tx_queue_depth u8
	DL_AIR_OP_CLOSE		= 5,	// none -> none
	DL_AIR_OP_RX_READ	= 6,	// none -> dropped u32, count u8, records
	DL_AIR_OP_RX_RESTART	= 7,	// none -> none
	DL_AIR_OP_TX_DATA	= 8,	// flags u8, nsyms u8, packed symbols -> space u8 (busy: queue full)
	DL_AIR_OP_TX_KEY	= 9,	// max_ms u16 -> none
	DL_AIR_OP_TX_END	= 10,	// none -> none
	DL_AIR_OP_TX_ABORT	= 11,	// none -> none
};

// DL_CMD_SATELLITE operations (first payload byte; docs/spec/satellite.md 6)
enum {
	DL_SAT_OP_INFO = 0,	// -> version u8, capacity u16, installed count u16
	DL_SAT_OP_LIST,		// start u16 -> count u8, then (catalog ID u32, epoch Unix seconds u32) entries
	DL_SAT_OP_BEGIN,	// count u16, bytes u16, CRC-32 u32 -> transaction ID u16
	DL_SAT_OP_DATA,		// transaction ID u16, offset u16, up to 59 data bytes -> next offset u16
	DL_SAT_OP_COMMIT,	// transaction ID u16, CRC-32 u32 -> none
	DL_SAT_OP_ABORT,	// transaction ID u16 -> none
	DL_SAT_OP_SYNC_CHANNELS,	// none -> ensure installed satellites have channels in the Satellites zone
	DL_SAT_OP_PROFILE_GET,	// -> count u8, then selected frequency-profile catalog IDs u32
	DL_SAT_OP_PROFILE_SET,	// count u8, then up to 10 selected frequency-profile catalog IDs u32
	DL_SAT_OP_REPLACE_BEGIN,	// count u16, bytes u16, CRC-32 u32 -> transaction ID u16; replace full TLE inventory
	DL_SAT_OP_PROFILE_STAGE,	// transaction ID u16, count u8, then (ID, RX Hz, TX Hz u32, tone tenths u16); replacement only
	DL_SAT_OP_PROFILE_VALUES_GET,	// -> count u8, then (ID, RX Hz, TX Hz u32, tone tenths u16) records
	DL_SAT_OP_PROFILE_STAGE_CHUNK,	// transaction ID u16, total u8, offset u8, count u8, then profile records
	DL_SAT_OP_SYNC_CHANNELS_STATUS	// -> satellite_channels_sync_status_t
};

// DL_CMD_DSTAR operations (first payload byte; docs/spec/debuglink.md 3.32). u16 / u32 little endian
enum {
	DL_DSTAR_OP_CAL		= 0,	// field u8 (DL_DSTAR_CAL_*), value i32 -> none: stored in the settings, in force at once
	DL_DSTAR_OP_TEST	= 1,	// kind u8 (radio_dstar_test_t), hz u16, level u8 (% of 1 kHz deviation) -> none; BUSY on air
	DL_DSTAR_OP_UR		= 2,	// mode u8 (radio_dstar_ur_t), up to 7 characters (the reflector and module) -> none
	DL_DSTAR_OP_STATION	= 3,	// field u8 (DL_DSTAR_ST_*), text -> none; empty text: the codeplug's again
	DL_DSTAR_OP_KNOB	= 4,	// index u8, value i32 -> none: a board knob (the view's dstar.knob.* names, in order)
	DL_DSTAR_OP_RESET	= 5,	// none -> none: the voice path's counters zeroed
};
// DL_DSTAR_OP_CAL fields: -1 is the board's own value for the polarities and the high-passes
enum {
	DL_DSTAR_CAL_TX_1KHZ	= 0,	// the sample value for 1 kHz deviation, 0 = the board's
	DL_DSTAR_CAL_TX_INVERT	= 1,	// 0, 1 or -1
	DL_DSTAR_CAL_RX_INVERT	= 2,
	DL_DSTAR_CAL_TX_HPF	= 3,	// Hz, 0 = flat, -1
	DL_DSTAR_CAL_RX_HPF	= 4,
};
enum { DL_DSTAR_ST_MY = 0, DL_DSTAR_ST_SUFFIX = 1, DL_DSTAR_ST_MSG = 2 };

// DL_CMD_HWOPT operations (first payload byte; docs/spec/debuglink.md 3.25)
enum {
	DL_HWOPT_OP_LIST	= 0,	// none -> key=value text: hwopt.count, hwopt.<i>.name / value / restart / choices
	DL_HWOPT_OP_SET		= 1,	// option u8, choice u8 -> none (refused: the board didn't store it, or on air)
};

// DL_CMD_CHIP_REG chip DL_CHIP_MEM: peek, poke and pins (CONFIG_DEBUG_MEM; docs/spec/debuglink.md 3.24). The operation
// is the byte after the chip. u32 little endian. Width is 1, 2 or 4 bytes and the address a multiple of it. Everything
// but READ, ARM and PIN's read is refused unless armed, and while the radio transmits
enum {
	DL_MEM_OP_READ = 0,	// width u8, address u32, count u8 (1..DL_MEM_PEEK_MAX) -> status, the values (width each)
	DL_MEM_OP_WRITE = 1,	// width u8, address u32, value u32 -> status, the value read back u32
	DL_MEM_OP_SET = 2,	// the same: the value's bits set (read, or, write)
	DL_MEM_OP_CLEAR = 3,	// the same: the value's bits cleared
	DL_MEM_OP_ARM = 4,	// key u32 (DL_MEM_KEY) -> status: writes allowed for DL_MEM_ARM_MS
	DL_MEM_OP_DISARM = 5,	// -> status
	DL_MEM_OP_PIN = 6,	// pin u8 (the platform's index), action u8 (DL_MEM_PIN_*) -> status, state u8 (DL_MEM_PS_*)
};
enum { DL_MEM_PIN_READ = 0, DL_MEM_PIN_INPUT = 1, DL_MEM_PIN_LOW = 2, DL_MEM_PIN_HIGH = 3 };
#define DL_MEM_PS_OUTPUT	0x01u	// driven by the SoC
#define DL_MEM_PS_LEVEL		0x02u	// the level read at the pin
#define DL_MEM_PS_LATCH		0x04u	// the level it drives (or would)
#define DL_MEM_PEEK_MAX		64u
#define DL_MEM_ARM_MS		60000u
// The arming key, little endian in the payload: bytes 'P' 'O' 'K' 'E'. The host tool sends it only when asked to
// (rfoundry_debug.py --dangerous), so a write can't happen by accident
#define DL_MEM_KEY		0x454B4F50u
// DL_CMD_SUPPORT operations (the only payload byte; docs/spec/debuglink.md 3.29)
enum {
	DL_SUPPORT_OP_INFO	= 0,	// -> key=value text: source, repo, hw.<part>, image.addr / size
	DL_SUPPORT_OP_HASH	= 1,	// -> image.state pending (image.done) or done (image.sha256), or none
};

// DL_CMD_CHIP_REG's chip number for the SoC's own registers (board.system->reg): an address u32 follows, not a page and
// register. The board's RF chips are numbered below it
#define DL_CHIP_SOC		0xFFu
// DL_CMD_CHIP_REG's longest read with a length (chip, page, register, length): a field longer than 32 bits
#define DL_CHIP_REG_BYTES_MAX	32u
// DL_CMD_CHIP_REG's write of bytes: the length byte with this bit set, then that many bytes (a field longer than 32
// bits, such as a baseband's voice frames). At most DL_CHIP_REG_WRITE_MAX: the 64-byte request less the four in front
#define DL_CHIP_REG_WRITE	0x80u
#define DL_CHIP_REG_WRITE_MAX	60u
// Its chip number for peek, poke and pins (DL_MEM_OP_*, dl_mem.c): any address at 1, 2 or 4 bytes once armed
#define DL_CHIP_MEM		0xFEu

// DL_CMD_AUDIO_PROBE's first operations (the rest in debuglink_audio_probe.c): the ones the air may ask (7.3)
#define DL_PROBE_OP_STATUS	0u
#define DL_PROBE_OP_REG_READ	1u
#define DL_PROBE_OP_REG_WRITE	2u

// DL_CMD_RX2 operations (first payload byte; docs/spec/debuglink.md 3.22). The token is u32 little endian
enum {
	DL_RX2_OP_INFO = 0,	// -> status, flags u8 (DL_RX2_F_*)
	DL_RX2_OP_BRIDGE = 1,	// token u32 -> status; after the reply the radio bridges the cable to the second SoC
	DL_RX2_OP_RESTART = 2,	// token u32 -> status: restart the second SoC
	DL_RX2_OP_FORWARD = 3,	// command u8, its payload -> status, then the second SoC's reply payload (its status first)
};
#define DL_RX2_F_PRESENT	0x01u	// the board has a second receiver
#define DL_RX2_F_UP		0x02u	// it answers
#define DL_RX2_F_BRIDGE		0x04u	// the update bridge is there
#define DL_RX2_F_RESTART	0x08u	// so is the restart
#define DL_RX2_F_FORWARD	0x10u	// so is FORWARD, to the second SoC's own debug link server
#define DL_RX2_TOKEN		0x47445242u	// 'BRDG

// DL_CMD_WATCHDOG operations (first payload byte; docs/spec/debuglink.md 3.21). u32 little endian. Every test ends in
// a watchdog reset, and the reset is what it checks
enum {
	DL_WDT_OP_CLEAR_GAP = 0,	// -> status: restart the longest idle gap measurement (watchdog.max_gap_ms)
	DL_WDT_OP_TEST = 1,		// kind u8 (DL_WDT_TEST_*), token u32 -> status; the test starts after the reply
	DL_WDT_OP_LOAD = 2,		// arg u32 x3, token u32 -> status: re-arm with a raw load (platform units,
					// hal_watchdog_test_load), then starve; unavailable where the platform has no such test
};
enum {
	DL_WDT_TEST_STARVE = 1,		// the idle task stops feeding; everything else runs on (the link answers until the reset)
	DL_WDT_TEST_SPIN = 2,		// the host link's task spins with interrupts on: the idle task never runs again
	DL_WDT_TEST_IRQ_OFF = 3,	// the host link's task spins with the kernel's interrupts masked
};
// The tests' guard, little endian in the payload: bytes 'W' 'D' 'O' 'G', so a stray frame can't reset the radio
#define DL_WDT_TOKEN		0x474F4457u

// DL_CMD_CRASH operations (first payload byte; docs/spec/debuglink.md 3.19)
enum {
	DL_CRASH_OP_CLEAR = 0,	// -> status: forget the kept record
	DL_CRASH_OP_TEST = 1,	// kind u8 (DL_CRASH_TEST_*), token u32 -> status; the crash comes after the reply
};
// HANG: the host link's task spins with interrupts on and the watchdog fed as usual, so the hang check (crash-log.md
// 1.1) keeps the record; unavailable without CONFIG_WATCHDOG
enum { DL_CRASH_TEST_TRAP = 1, DL_CRASH_TEST_ASSERT = 2, DL_CRASH_TEST_HANG = 3, DL_CRASH_TEST_STALL = 4 };
// The test's guard, little endian in the payload: bytes 'C' 'R' 'S' 'H' (as CRASH_MAGIC), so a stray frame can't crash
// the radio
#define DL_CRASH_TOKEN		0x48535243u

// DL_CMD_DMR_DATA operations (first payload byte; docs/spec/debuglink.md 3.12). IDs are u32 little endian
enum {
	DL_DATA_OP_SMS = 1,		// dst u32, flags u8 (bit 0 group, 1 ACK requested, 2 ETSI, 3 the radio's format), text
	DL_DATA_OP_CALL_ALERT,		// dst u32
	DL_DATA_OP_RADIO_CHECK,		// dst u32
	DL_DATA_OP_SETTINGS,		// ARS server u32 (0 off), flags u8 (bit 0 radio check reply, 1 call alert ack, 2 LRRP,
					// 3 SMS in ETSI form, 4 radio check in ETSI form)
	DL_DATA_OP_INBOX,		// index u8 (0 newest) -> src u32, dst u32, group u8, flags u8 (bit 0 unread, 1 ETSI), text
	DL_DATA_OP_MARK_READ,		// index u8
	DL_DATA_OP_EMERGENCY,		// u8: 0 cancel, 1 start (the emergency key), 2 dismiss the alert
	DL_DATA_OP_EMERGENCY_SETTINGS,	// mode u8, dst u32 (0 the channel's), flags u8 (bit 0 dst is a radio, 1 ETSI FID,
					// 2 no alert tone), alarm tries u8, hot mic s u8
	DL_DATA_OP_IP_SETTINGS,		// compression u8 (0 off, 1 auto, 2 all), confirmed u8 (0 off, 1 rules, 2 all), tries u8
					// (0 the default, 1-8), rule u32 x 2 (0 unused, a radio ID, or 0x80000000 | a UDP port),
					// optional off-net gateway ID u32 (0 none; left as it is when absent)
	DL_DATA_OP_IP_SEND,		// dst u32, flags u8 (bit 0 group, bit 1 an IPv4 destination follows), source port u16,
					// destination port u16, with bit 1 the IPv4 destination u32, payload: a UDP datagram
					// into the IP gateway's air path as if from the host (CONFIG_DMR_IP_GATEWAY)
	DL_DATA_OP_TX_SPACING,		// guard ms u16, chain u8 (0 off, 1 on): the data service's spacing of our transmissions,
					// RAM only, for the SDR bench's comparison (docs/spec/dmr-data.md 12.6)
	DL_DATA_OP_IP_CONFIRMED_RATE,	// u8: the rate of confirmed IP packets, 0 rate 3/4 (the default), 1 rate 1/2, 2 rate 1;
					// RAM only, to tell a rate's coding from the rest of the packet on the SDR bench
};

// DL_CMD_STORAGE operations (first payload byte; docs/spec/debuglink.md 3.13)
enum {
	DL_STORAGE_OP_INFO = 0,		// -> region u8 (0 none, 1 ours, 2 foreign), claim pending u8, then u32 pairs (address,
					// size): settings ring, journal, calibration copy
	DL_STORAGE_OP_READ,		// address u32, length u16 (<= DL_MEM_READ_MAX) -> address u32, the bytes. SPI flash, only
					// inside the three ranges
	DL_STORAGE_OP_CLAIM,		// token u32 (the chip UID's low word) -> reason u8 (as REBOOT's); the erase follows in
					// the housekeeping task: poll the view's storage.region
};

// DL_CMD_APRS operations (first payload byte; docs/spec/debuglink.md 3.16)
enum {
	DL_APRS_OP_SEND_NOW = 1,	// a position beacon now (-> REFUSED: no callsign, frequency or position)
	DL_APRS_OP_STATUS,		// text: a status packet
	DL_APRS_OP_MESSAGE,		// "CALL text": a message with acks (-> BUSY: one still waiting)
	DL_APRS_OP_TEST_CALL,		// callsign (0-9 characters, empty = back to the settings): RAM only
	DL_APRS_OP_SET,			// field u8 (DL_APRS_F_*), value u32 (signed as two's complement): saved
	DL_APRS_OP_NMEA,		// an NMEA sentence, as from the host ("$GPRMC,...*hh")
};

// DL_APRS_OP_SET fields
enum {
	DL_APRS_F_TX = 0,		// automatic beacons 0/1
	DL_APRS_F_REGION,		// aprs_region_t
	DL_APRS_F_FREQ_HZ,		// the custom region's frequency
	DL_APRS_F_SSID,			// 0-15
	DL_APRS_F_LAT,			// fixed position, 1e-7 degree
	DL_APRS_F_LON,
	DL_APRS_F_POS_SRC,		// position_pref_t
	DL_APRS_F_INTERVAL_S,		// 0 = none (the engine keeps its minimum)
	DL_APRS_F_SMART,		// SmartBeaconing 0/1
	DL_APRS_F_VIA,			// aprs_via_t
	DL_APRS_F_DMR_DST,		// digital destination ID
	DL_APRS_F_LEVEL,		// AFSK level 0-100
	DL_APRS_F_PATH,			// aprs_path_t
	DL_APRS_F_KISS,			// KISS TNC on the host port 0/1
	DL_APRS_F_DMR_UDT,		// ETSI UDT instead of LRRP 0/1
	DL_APRS_F_AFTER_PTT,		// beacon after an over 0/1
	DL_APRS_F_DISTANCE_M,		// distance trigger, 0 = off
	DL_APRS_F_RX,			// receive on the APRS frequency 0/1
	DL_APRS_F_IGATE,		// RF -> APRS-IS 0/1
	DL_APRS_F_IGATE_TX,		// APRS-IS -> RF 0/1
	DL_APRS_F_DIGI,			// aprs_digi_mode_t
	DL_APRS_F_TXDELAY,		// 10 ms units, 5-100
	DL_APRS_F_DMR_GPS,		// our position in DMR voice calls (ETSI GPS Info) 0/1
	DL_APRS_F_TO_IS,		// our own packets to APRS-IS (the host helper, or the radio's own client) 0/1
	DL_APRS_F_POWER,		// RF power: 0 = the radio's current level, n = the board's level n - 1
	DL_APRS_F_AMBIGUITY,		// position ambiguity 0-4 (APRS101 ch. 8), for APRS packets and DMR reports
	DL_APRS_F_MUTE,			// the speaker silent on the APRS frequency 0/1
};

// DL_CMD_SNMP operations (first payload byte; docs/spec/debuglink.md 3.17)
enum {
	DL_SNMP_OP_SET = 0,		// field u8 (DL_SNMP_F_*), value u32: saved (the trap port: RAM only)
	DL_SNMP_OP_COMMUNITY,		// which u8 (0 read, 1 write), the text (0-32 bytes; empty: read "public", write none)
	DL_SNMP_OP_TEST_TRAP,		// queue a coldStart notification now
};
#define DL_SNMP_COMMUNITY_MAX	32

// DL_SNMP_OP_SET fields
enum {
	DL_SNMP_F_FLAGS = 0,		// SNMP_CFG_* bits (core/snmp/snmpMib.h)
	DL_SNMP_F_RF_MANAGER,		// DMR ID for RF notifications, 0 = none
	DL_SNMP_F_RF_GAP_S,		// seconds between RF notifications, 0 = 60, else 10-3600
	DL_SNMP_F_TRAP_PORT,		// the host's notification port, 0 = 162 (RAM only)
};

#endif
