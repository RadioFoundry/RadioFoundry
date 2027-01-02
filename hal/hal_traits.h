// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Hardware traits the core has code for that few boards share. A board that has one says BOARD_<TRAIT> := y in its
// board.mk (BOARD_NO_PCM in its config.mk, which config/features.mk reads too), and the Makefile passes each as
// RFOUNDRY_<TRAIT> = 0 or 1, so the other boards' images carry none of that code. The board still states the trait
// at run time (board_t.caps, its hooks); these only let the compiler drop the paths no board in the build can take.
// Not given (the host tests, the bench tools): on, so every path builds and runs there.
#ifndef HAL_TRAITS_H
#define HAL_TRAITS_H

// The DMR modem is a whole baseband the MCU talks to in packets (docs/spec/modem-sct.md): it keeps the slots, codes
// the voice and plays it itself (CAP_MODEM_VOICE). The hooks only such a modem fills: hal_dmr_modem_t's play_*,
// tx_release, slot_verified, clears_crc9 and cach_ticks, board_t.chip_reg_bytes,
// hal_radio_t.dmr_wake_listen. A modem driven by frame registers (HR_C6000, HR_C7000) fills none of them
#ifndef RFOUNDRY_PACKET_MODEM
#define RFOUNDRY_PACKET_MODEM	1
#endif

// No PCM path from the MCU to the speaker: beeps go through the radio's tone hook (hal_radio_t.beep_tone)
#ifndef RFOUNDRY_NO_PCM
#define RFOUNDRY_NO_PCM		1
#endif

// The DMR voice runs through the MCU (core/dmr/ambe/ambeVoice.h): its frames, queues and vocoder calls between the call
// stack and hal_audio_t. The Makefile gives 0 with BOARD_NO_PCM, where no audio callback could empty the queues
#ifndef RFOUNDRY_MCU_VOICE
#define RFOUNDRY_MCU_VOICE	1
#endif

// The air tap gives the derivative of the deviation (hal_baseband_t.rx_slope_hz): the soft modem integrates it
#ifndef RFOUNDRY_SLOPE_TAP
#define RFOUNDRY_SLOPE_TAP	1
#endif

// A second volume knob, side B's (hal_power_t.volume_b): the view and the volume bar show both
#ifndef RFOUNDRY_VOLUME_B
#define RFOUNDRY_VOLUME_B	1
#endif

// A volume knob whose readings move with the knob at rest, from receive audio on it or the transmitter's load: they go
// through volume_knob_follow (core/radio/volume_pot.h), whose settings a board can change
#ifndef RFOUNDRY_KNOB_FILTER
#define RFOUNDRY_KNOB_FILTER	1
#endif

// Temperature sensors the board lists (board_t.temp): the readings (core/app/temp.c), the debug link's sensors view and
// SNMP's rfoundryTempTable (docs/spec/temperature.md)
#ifndef RFOUNDRY_TEMP
#define RFOUNDRY_TEMP		1
#endif

// A hand mic whose held * and # are Quick and Context, on a radio with no key lock (board_t.no_key_lock,
// docs/spec/ui.md): the UI's paths for it (board_no_key_lock())
#ifndef RFOUNDRY_HELD_STAR_QUICK
#define RFOUNDRY_HELD_STAR_QUICK	1
#endif

// A charger the board reads (hal_power_t.charging), or a power switch read at start (hal_power_t.switch_at_start):
// the status bar's charging battery, and the charging screen while the radio is switched off
#ifndef RFOUNDRY_CHARGE
#define RFOUNDRY_CHARGE		1
#endif

// The radio is switched off with a held button (mobiles), not a switch on the volume knob: the two kinds of power
// switch (core/radio/power_switch.h)
#ifndef RFOUNDRY_POWER_BUTTON
#define RFOUNDRY_POWER_BUTTON	1
#endif

// A modem that runs NXDN and its voice itself (board_t.nxdn, hal_nxdn_modem.h): the NXDN engine's modem session
#ifndef RFOUNDRY_NXDN_MODEM
#define RFOUNDRY_NXDN_MODEM	1
#endif

// The RF chip's receiver settles through the first half of a burst heard right after one of ours: the DMR engine slices
// its first half again once the board sets hrc7000_t.rx_settles (docs/spec/modem-hrc7000.md 5.4)
#ifndef RFOUNDRY_RX_SETTLES
#define RFOUNDRY_RX_SETTLES	1
#endif

// A board whose modem sends P25 and NXDN as samples, with the path measured (hrc_dmr_board_t.tx_path,
// docs/spec/modem-hrc7000.md 10.3): the pulse filter in the modem's driver
#ifndef RFOUNDRY_AIR_PCM_TX
#define RFOUNDRY_AIR_PCM_TX	1
#endif

// An RF chip whose ID read isn't confirmed on the board: an answered ID not in BOARD_RF_CHIPS picks the set-up by the
// synthesizer lock alone, as for a chip that doesn't answer, instead of blocking transmit
#ifndef RFOUNDRY_RF_ID_BY_LOCK
#define RFOUNDRY_RF_ID_BY_LOCK	1
#endif

#endif
