// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The board descriptor: everything the core may know about the radio it runs on.
// Core code reads this at run time; it never tests a radio define.
#ifndef HAL_BOARD_H
#define HAL_BOARD_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_display.h"
#include "hal_input.h"
#include "hal_bt.h"
#include "hal_radio.h"
#include "hal_power.h"
#include "hal_flash.h"
#include "hal_dmr_modem.h"
#include "hal_nxdn_modem.h"
#include "hal_audio.h"
#include "hal_audio_tap.h"
#include "hal_vocoder.h"
#include "hal_stream.h"
#include "hal_system.h"
#include "hal_cps.h"
#include "hal_netif.h"
#include "hal_bcast.h"
#include "hal_gps.h"
#include "hal_afsk.h"
#include "hal_air.h"
#include "hal_baseband.h"
#include "hal_rx2.h"
#include "hal_temp.h"
#include "hal_hwopt.h"
#include "hal_fota.h"
#include "hal_traits.h"

typedef struct {
	uint32_t lo_hz;
	uint32_t hi_hz;
	bool tx;		// transmit allowed in this range
} band_t;

enum {
	CAP_KEYPAD	= 1u << 0,
	CAP_ENCODER	= 1u << 1,
	CAP_GPS		= 1u << 2,
	CAP_DMR		= 1u << 3,
	CAP_VOLUME_POT	= 1u << 4,
	// The channel receiver demodulates AM in the air band (108-137 MHz, receive only; radio/radio_am.h). The band
	// table must hold an RX-only band covering it, and board.radio->rx_am must be set
	CAP_AM_RX	= 1u << 5,
	// A separate broadcast FM receiver (board.bcast, hal_bcast.h)
	CAP_BCAST_FM	= 1u << 6,
	// The radio has no battery (a mobile on a fixed supply). The core shows no battery icon, percentage, menu item or
	// warning, never refuses to transmit for a battery, and reports no battery level. Unset: a battery radio
	CAP_NO_BATTERY	= 1u << 7,
	// Beeps can't sound while the radio transmits DMR (they share the modulator's audio path and are held off it). The
	// talk permit then plays before the first burst: DMR voice keys after a short hold in which the radio still
	// receives and the tone sounds (dmr_call_config_t.permit_hold_ms)
	CAP_BEEP_NOT_ON_AIR = 1u << 8,
	// The DMR modem encodes and plays the voice itself (a baseband with its own vocoder and codec path): voice bits
	// never reach the MCU, so DMR voice needs no board.vocoder, and what works on the voice bits (privacy, recording,
	// a hotspot's voice) has nothing to work on. The modem still takes and reports bursts in their slots. Needs
	// BOARD_PACKET_MODEM := y in board.mk too (hal_traits.h; the core tests board_modem_voice())
	CAP_MODEM_VOICE	= 1u << 9,
	// The status LED mixes red, green and blue. The core then shows cyan for a digital reception and orange for a
	// repeater role, and sends LED_BLUE to board.power->led (radio-features.md 5.7)
	CAP_LED_RGB	= 1u << 10,
	// Green flashes while a zone or VFO scan runs and nothing else lights the LED (radio-features.md 5.7)
	CAP_LED_SCAN_FLASH = 1u << 11,
	// Beeps can't sound while the radio transmits FM (the speaker is off, or its audio path is held off the modulator).
	// An FM start tone set to sound on the speaker then plays before keying: the transmitter keys once it has played
	// out. Independent of CAP_BEEP_NOT_ON_AIR: a radio can play beeps in FM TX and not in DMR TX
	CAP_BEEP_NOT_IN_FM_TX = 1u << 12,
};

// What a hardware identity line names (board_t.hw_line; docs/spec/support-info.md 2)
enum {
	BOARD_HW_DMR,		// the DMR modem chip
	BOARD_HW_RF,		// an RF chip (one line each where there are several)
	BOARD_HW_BOARD,		// the board's revision or production batch, where a model has several
	BOARD_HW_COUNT
};

// One band's power level names, where a board's levels give different powers per band (board_t.power_bands)
typedef struct {
	uint32_t lo_hz, hi_hz;		// the transmit frequencies it covers
	const char *const *names;	// power_count labels, lowest first
} board_power_band_t;

typedef struct {
	const char *name;
	// Optional: the model the radio finds itself where the image stamp is blank (docs/spec/image-stamp.md), such as in
	// the flash past this image; NULL or "" for none (the name shows)
	const char *(*model_found)(void);
	// Optional, with model_found: a 16-byte flash word no install, update or FOTA stage writes (the top of the flash),
	// where the radio keeps the model it found, read while the stamp is blank; erased (0xFF) until then. model_program
	// programs it once; false on a refusal
	const volatile uint8_t *model_word;
	bool (*model_program)(const volatile uint8_t *word, const uint8_t src[16]);
	uint32_t caps;
	const band_t *bands;
	uint8_t band_count;
	// Optional: the last rx_ext_count entries of bands are a receive-only range past the radio's rated bands, in force
	// only while *rx_ext_on (Settings > Advanced, off by default; docs/spec/radio-features.md). Read the table through
	// board_band_count(), and never set tx on these entries
	uint8_t rx_ext_count;
	bool *rx_ext_on;
	uint8_t power_count;
	const char *const *power_names;	// short labels for the status line, power_count entries
	// Optional: the labels per band, where a level's power differs between bands (a top level of 45 W on one band and
	// 50 W on the other). Each band has power_count levels, so a stored level is the same step on every band. A
	// frequency in no entry gets power_names. Read through board_power_name()
	const board_power_band_t *power_bands;
	uint8_t power_band_count;
	uint8_t power_default;
	// Optional, where a firmware change gave the radio another level count and the channels' saved power bytes would
	// name other powers now: the count they were saved under, and power_legacy[i], the level now nearest in power to
	// that count's level i. A settings record of that count (or of 0, from before the count was stored) has the
	// channels rewritten once at start-up (codeplug_power_migrate), and the new count saved only after a full pass. The
	// byte of each level power_legacy names must read back as that same level under the old count's rule, so a pass
	// cut short and run again leaves what it wrote. Other levels' bytes may not: a channel set to one of them between
	// the two starts can move
	uint8_t power_legacy_count;
	const uint8_t *power_legacy;
	const hal_display_t *display;
	const hal_input_t *input;
	const keymap_entry_t *keymap;
	uint8_t keymap_len;
	// The keys the user may reassign (Settings > Keys, the codeplug's quick-key slots; core/input/keyassign.h), as key
	// map bits in role order, up to KEYASSIGN_ROLES: every key with a function of its own (side keys, numbered SK1,
	// SK2, ... from the top, then programmable and function keys), not the keys the menus need (select, back, QUICK,
	// CONTEXT, digits, PTT). side_key_names: each one's name as printed on the radio, for Settings ("SK1", "P1")
	const uint8_t *side_keys;
	const char *const *side_key_names;
	uint8_t side_key_count;
	// Keys the menus need that are also programmable on Home (arrows printed P1, P2): their press and long press do
	// the user's function on Home and stay the key map's elsewhere. Roles after the side keys (side_key_count + i),
	// up to KEYASSIGN_HOME_KEYS, and side + home keys up to KEYASSIGN_ROLES. home_key_names as printed on the radio
	const uint8_t *home_keys;
	const char *const *home_key_names;
	uint8_t home_key_count;
	// Optional: what the screen hints call the keys that send QUICK and CONTEXT on a radio without * and # keys
	// ("P1", "P2"; docs/spec/ui.md 1); NULL: "*" and "#"
	const char *quick_label;
	const char *context_label;
	// Optional: the key whose hold sends QUICK (the key lock) when it isn't the quick_label key ("MENU"), for the hints'
	// "hold *"; NULL: quick_label
	const char *lock_label;
	// The key lock is long BACK from Home (long BACK unlocks it, as long QUICK still does), for a radio whose OK key's
	// hold is held OK (the save) rather than long QUICK; long BACK elsewhere still goes Home. false: long QUICK only
	bool lock_on_back;
	// No key lock at all (a mobile: nothing presses its keys in a pocket, and its hand mic may be its only keypad). No
	// hold locks and auto lock never fires; a held QUICK is a QUICK press and a held CONTEXT off a DMR channel a CONTEXT
	// press (on a DMR channel it stays the talk target picker), so a mic with Down and Up on * and # reaches Quick and
	// Context from their holds. Settings > Key lock is dimmed and says so. A side key set to key lock still locks
	bool no_key_lock;
	// In text entry * types a space and 0 starts at + (the AnyTone keypads' printed signs), held * deletes; false:
	// * deletes and 0 starts at the space
	bool text_star_space;
	const hal_radio_t *radio;
	const hal_power_t *power;
	const hal_flash_t *flash;
	const hal_flash_range_t *flash_range;	// optional (NULL: none): a range of flash claimable for foreign data
	const hal_dmr_modem_t *dmr;	// NULL on FM-only radios
	const hal_audio_t *audio;
	const hal_vocoder_t *vocoder;
	// Optional, a board whose modem plays the voice (CAP_MODEM_VOICE, no vocoder): VERSION's codec= for the modem's own
	// voice code, "<chip>-<software version>" as the modem reports it, "<chip>-unknown" until it answers. NULL: none
	const char *(*modem_codec)(void);
	// Optional: true when the modem's software version can't carry the voice of the air modes (P25, NXDN, YSF); PTT
	// there is refused (TXDENY_MODEM_VERSION). NULL, or false: supported, or not known yet
	bool (*modem_version_unsupported)(void);
	// True while something the boot screen should cover is still starting (a baseband booting); the UI holds the
	// splash until it is false, so it must end by itself. NULL: the splash has its fixed time only
	bool (*boot_busy)(void);
	const hal_stream_t *host_port;	// the link to a host computer (MMDVM hotspot, CPS); NULL if none
	// Optional: the Bluetooth module (CONFIG_BT; drivers/bluetooth, docs/spec/bluetooth.md). NULL: none
	const hal_bt_t *bt;
	// Optional: line i of a board diagnostics page (raw readings for bench checks); false past the last line
	bool (*diag_line)(uint8_t i, char *buf, uint8_t len);
	// Optional: zero the counters behind diag_line (the debug link's RESET_COUNTERS)
	void (*diag_reset)(void);
	// Optional: line i of the board's own debug link view keys as "key=value" (the debug link's `board` section adds
	// the "board." prefix; the keys are listed in the radio's hardware spec); false past the last line
	bool (*view_line)(uint8_t i, char *buf, uint8_t len);
	// Optional: true when a marker the board reads suggests the radio is another hardware version than the image was
	// built for (a build option such as POWER). Only a warning, since the marker may be wrong: the radio still
	// transmits. The diagnostics page shows it, and the debug link as board.variant_mismatch. NULL: never
	bool (*variant_mismatch)(void);
	// Optional: line i of the radio's hardware identity for About and the support info (docs/spec/support-info.md 2):
	// *role a BOARD_HW_*, the part and what the board knows of its version or variant in buf ("FD6818 set-up B").
	// Only what the board already holds (read at start-up, detected, stored): never a bus transfer, since the UI task
	// calls it when About opens. False past the last line
	bool (*hw_line)(uint8_t i, uint8_t *role, char *buf, uint8_t len);
	// Optional: chip identity, raw memory reads, reboot modes (hal_system.h)
	const hal_system_t *system;
	// Battery warnings (the radio core's battery monitor): below battery_low_mv the radio warns, below
	// battery_critical_mv it refuses to transmit (and may switch off). 0 = no warning of that kind
	uint16_t battery_low_mv;
	uint16_t battery_critical_mv;
	// Below battery_empty_mv the radio can't run its loads: it switches off (whatever the battery_off_s setting) and
	// starts only BATT_START_MARGIN_MV above it, instead of resetting under load again and again. 0 = no such level
	uint16_t battery_empty_mv;
	// Optional: the open-firmware CPS shim's view of the radio (hal_cps.h)
	const hal_cps_t *cps;
	// Optional: the USB network personality (hal_netif.h); NULL when not built
	const hal_netif_t *netif;
	// Optional: taps on the audio path (hal_audio_tap.h); NULL when the board has none
	const hal_audio_tap_t *audio_tap;
	// Optional: a PCM stream for a host audio session only (USRP), on a board whose radio has no PCM stream of its
	// own (audio NULL): FM receive audio as its input (drivers/audio/tap_stream). The radio's users never see it
	const hal_audio_t *host_audio;
	// Optional: the broadcast FM receiver (hal_bcast.h); NULL when the board has none or it isn't built
	const hal_bcast_t *bcast;
	// Optional: APRS AFSK through the FM transmitter, and received audio for the demodulator (hal_afsk.h); NULL when
	// not built or the radio can't
	const hal_afsk_t *afsk;
	// Optional: the air interface of the board's modem chip, for digital modes the core frames itself (hal_air.h);
	// NULL when not built or the chip has no such mode
	const hal_air_t *air;
	// Optional: a modem that runs NXDN and its voice itself (hal_nxdn_modem.h). When given, NXDN runs on it, not on air
	const hal_nxdn_modem_t *nxdn;
	// Optional: sample taps on the discriminator and the modulator (hal_baseband.h); NULL when the board has none
	const hal_baseband_t *baseband;
	// Optional, with CAP_GPS: the GPS receiver (hal_gps.h); NULL when not built
	const hal_gps_t *gps;
	// Optional: a second receiver, so dual watch hears both channels at once (hal_rx2.h); NULL on one-receiver radios
	const hal_rx2_t *rx2;
	// Optional: the temperature sensors and the fan (hal_temp.h); NULL on a radio with none the firmware reads
	const hal_temp_t *temp;
	// Optional: the radio is about to jump to the RAM monitor (CONFIG_STUB_ENTRY), past the transmit checks and
	// tx_off, interrupts still on. For what the monitor can't do itself: status LEDs on another SoC show it is running
	void (*stub_entering)(void);
	// Optional: bench access to the radio's RF chip registers (the debug link's CHIP_REG, docs/spec/debuglink.md
	// 3.24). chip and page are the board's numbering (its hardware page lists them), chip below 0xFF (the SoC's).
	// Writes val when write, then sets *val to the register as read back (a write-only register: the value written).
	// False for a chip, page or register it doesn't offer. NULL: none
	bool (*chip_reg)(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
	// Optional: CHIP_REG's fields longer than 32 bits on the same chips. n == 0 reads, such as a baseband's version
	// text: the register into out, at most cap bytes; returns the bytes read. n > 0 writes data (n bytes, such as a
	// baseband's voice frames) and returns the bytes of the chip's answer put in out (0 for a plain acknowledgment;
	// out may be NULL with cap 0). -1 for a chip, page or register it doesn't
	// offer, a length it refuses, or no answer. May wait for the chip (up to a few hundred ms). NULL: none
	int (*chip_reg_bytes)(uint8_t chip, uint8_t page, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			      uint8_t cap);

	// Optional: hardware options a person states because software can't read them (hal_hwopt.h): Settings >
	// Advanced > Hardware and the debug link's HWOPT. NULL / 0 = none. Only in a build whose board.mk says
	// BOARD_HWOPTS := y (RFOUNDRY_HWOPTS, hal_hwopt.h)
#if RFOUNDRY_HWOPTS
	const hal_hwopt_t *hwopts;
	uint8_t hwopt_count;
#endif
	// Optional: the FOTA staging area and the application region (hal_fota.h, docs/spec/fota.md). NULL: none. Only in a
	// CONFIG_FOTA build
#if defined(CONFIG_FOTA) && CONFIG_FOTA
	const hal_fota_t *fota;
#endif
} board_t;

extern const board_t board;

// No key lock, the mic's held * and # being Quick and Context (board_t.no_key_lock): constant false in a build
// without the HELD_STAR_QUICK trait (hal_traits.h), so none of that path is built
static inline bool board_no_key_lock(void)
{
	return RFOUNDRY_HELD_STAR_QUICK && board.no_key_lock;
}

// The DMR modem plays the voice itself (CAP_MODEM_VOICE): constant false in a build without a packet modem
// (hal_traits.h), so none of that path is built
static inline bool board_modem_voice(void)
{
	return RFOUNDRY_PACKET_MODEM && (board.caps & CAP_MODEM_VOICE) != 0;
}

// VERSION's codec= (docs/spec/debuglink.md 3.1): the vocoder's check, or where the modem plays the voice its own
// version (board_t.modem_codec, set in DMR builds only); none without either
static inline const char *board_codec_id(void)
{
	if (RFOUNDRY_PACKET_MODEM && board.vocoder == NULL && board.modem_codec != NULL)
		return board.modem_codec();
	return hal_vocoder_id(board.vocoder);
}

// The band table in force, band_count entries: board.bands, or on a board built with BOARD_BANDS_ALT (board.mk) the
// board's own pick, one table per hardware variant start-up finds (another RF section with other synthesizer edges)
#ifdef BOARD_BANDS_ALT
const band_t *board_bands(void) __attribute__((pure));
#else
static inline const band_t *board_bands(void)
{
	return board.bands;
}
#endif

#ifndef RFOUNDRY_CHANNEL_SWITCH
#define RFOUNDRY_CHANNEL_SWITCH	0	// set by the Makefile from board.mk's BOARD_CHANNEL_SWITCH
#endif

// The radio has a channel switch read as a position (hal_input_t.position). A constant false in a build whose
// board.mk doesn't say BOARD_CHANNEL_SWITCH := y, so the code behind it drops out
static inline __attribute__((always_inline)) bool board_channel_switch(void)
{
#if RFOUNDRY_CHANNEL_SWITCH
	return board.input != NULL && board.input->position != NULL;
#else
	return false;
#endif
}

// The entries of board.bands in force now: the receive-only extension counts only while it is on
static inline uint8_t board_band_count(void)
{
#if defined(CONFIG_RX_EXT) && !CONFIG_RX_EXT
	return board.band_count;	// a build without the switch: the table as it is, no test on every band lookup
#endif
	return (board.rx_ext_count != 0u && !*board.rx_ext_on) ? (uint8_t)(board.band_count - board.rx_ext_count)
							       : board.band_count;
}

static inline void board_rx_ext_set(bool on)
{
#if defined(CONFIG_RX_EXT) && !CONFIG_RX_EXT
	(void)on;
	return;
#endif
	if (board.rx_ext_count != 0u) {
		*board.rx_ext_on = on;
	}
}

// The board suspects the image was built for another hardware version of the radio (board_t.variant_mismatch)
static inline bool board_variant_mismatch(void)
{
	return board.variant_mismatch != NULL && board.variant_mismatch();
}

// The radio runs from a battery (every handheld). False for a mobile on a fixed supply (CAP_NO_BATTERY)
static inline bool board_has_battery(void)
{
	return (board.caps & CAP_NO_BATTERY) == 0;
}

// How a helper too large for a copy in every file is defined: weak without link-time optimization, so the linker keeps one
#if defined(RFOUNDRY_NO_LTO)
#define BOARD_HELPER	__attribute__((weak))
#else
#define BOARD_HELPER	static inline
#endif

// hz is in one of the radio's bands (board_bands()), and one that may transmit when need_tx
BOARD_HELPER bool board_in_band(uint32_t hz, bool need_tx)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		const band_t *b = &board_bands()[i];
		if (hz >= b->lo_hz && hz <= b->hi_hz && (b->tx || !need_tx)) {
			return true;
		}
	}
	return false;
}

// The board's hardware options: how many (0 on a board without, a constant 0 in a build without: the code that walks
// them folds away), and option i < board_hwopt_count()
static inline uint8_t board_hwopt_count(void)
{
#if RFOUNDRY_HWOPTS
	return board.hwopts != NULL ? board.hwopt_count : 0u;
#else
	return 0u;
#endif
}

static inline const hal_hwopt_t *board_hwopt(uint8_t i)
{
#if RFOUNDRY_HWOPTS
	return &board.hwopts[i];
#else
	(void)i;
	return NULL;
#endif
}

// The first hardware option a person still has to act on (HWOPT_ST_ASK or HWOPT_ST_RESTART, hal_hwopt.h), or NULL
static inline const hal_hwopt_t *board_hwopt_pending(void)
{
	for (uint8_t i = 0; i < board_hwopt_count(); i++) {
		uint8_t st = hwopt_state(board_hwopt(i));
		if (st == HWOPT_ST_ASK || st == HWOPT_ST_RESTART) {
			return board_hwopt(i);
		}
	}
	return NULL;
}

// Some band may transmit: false on a radio whose transmitter isn't written yet
static inline bool board_can_tx(void)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (board_bands()[i].tx) {
			return true;
		}
	}
	return false;
}

// The transmit band hz is in (an index into board_bands()), or -1
static inline int board_tx_band(uint32_t hz)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		const band_t *b = &board_bands()[i];
		if (b->tx && hz >= b->lo_hz && hz <= b->hi_hz) {
			return i;
		}
	}
	return -1;
}

// A repeater offset carries to a new RX frequency only within one transmit band: RX before and after and the TX it
// gives all in it (a UHF offset means nothing on VHF, even where TX would land in a band)
// A power level's label at a transmit frequency (power_bands, else power_names); "?" for no such level
static inline const char *board_power_name(uint8_t level, uint32_t tx_hz)
{
	if (level >= board.power_count) {
		return "?";
	}
	for (uint8_t i = 0; i < board.power_band_count; i++) {
		const board_power_band_t *b = &board.power_bands[i];
		if (tx_hz >= b->lo_hz && tx_hz <= b->hi_hz) {
			return b->names[level];
		}
	}
	return board.power_names != NULL ? board.power_names[level] : "?";
}

static inline bool board_offset_carries(uint32_t old_rx, uint32_t new_rx, uint32_t new_tx)
{
	int band = board_tx_band(new_rx);
	return band >= 0 && board_tx_band(old_rx) == band && board_tx_band(new_tx) == band;
}

// The voltage the radio measures: its battery, its DC input (no battery, hal_power_t.supply_mv set), or neither
typedef enum { BOARD_VOLTS_NONE, BOARD_VOLTS_BATTERY, BOARD_VOLTS_SUPPLY } board_volts_t;

static inline board_volts_t board_volts(void)
{
	if (board_has_battery())
		return BOARD_VOLTS_BATTERY;
	return board.power != NULL && board.power->supply_mv != NULL ? BOARD_VOLTS_SUPPLY : BOARD_VOLTS_NONE;
}

// Settings > Location > GPS took effect (a board without the hook has nothing to switch)
static inline void board_gps_enable(bool on)
{
	if (board.gps != NULL && board.gps->enable != NULL) {
		board.gps->enable(on);
	}
}

// The radio has a GPS receiver now: CAP_GPS with the driver built and, where the board detects the module at run time,
// its answer
static inline bool board_has_gps(void)
{
	return (board.caps & CAP_GPS) != 0 && board.gps != NULL &&
	       (board.gps->present == NULL || board.gps->present());
}

// The GPS module is powered and listened to now (a board that doesn't say: whenever it has one)
static inline bool board_gps_running(void)
{
	if (!board_has_gps()) {
		return false;
	}
	return board.gps->running == NULL || board.gps->running();
}

// The GPS receive counters (zero when the board doesn't count) and the rate listened at (0: unknown or given up)
static inline void board_gps_counts(uint32_t *good, uint32_t *bad, uint32_t *bytes, uint32_t *baud)
{
	*good = *bad = *bytes = *baud = 0;
	if (board.gps == NULL) {
		return;
	}
	if (board.gps->counts != NULL) {
		board.gps->counts(good, bad, bytes);
	}
	if (board.gps->baud != NULL) {
		*baud = board.gps->baud();
	}
}

// Clocks, pins, anything that must happen before the RTOS starts. Called from the platform's main()
void board_early_init(void);
// Transmitter off, now (docs/spec/crash-log.md 8): the TX supplies, the PA selects and keying, the PA drive DAC to 0,
// the modem's TX state where plain register writes stop it, and the RX/TX switch to receive where it is a plain pin.
// Called from fault handlers, the crash capture, before every software reset or jump out of the application, and
// first thing in the platform's main(), before the clocks are set up. So it runs with interrupts off and without the
// RTOS: register and GPIO writes only, no locks, no flash or NAND, no waits; it may run any number of times and
// leaves everything else (the power latch, the display) as it is. On the HR_C7000 it is RAM code (HRC_RAMFUNC)
void board_rf_safe(void);
// Start-up after the scheduler runs (drivers that sleep), from the first task
void board_init(void);

#endif
